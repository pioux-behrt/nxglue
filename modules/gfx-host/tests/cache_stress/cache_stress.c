// tests/cache_stress: the shared cache under concurrent processes ("Rules for
// sharing", 24.4 D35, D37). Four processes save into one cache root at once, 500 saves each over 5 rounds: random
// SPIR-V entries, pipeline-cache merges and seen-list flushes (one record each), two game ids (processes 0 and 2 run game 1, 1 and 3 game 2), and in each
// round one process is killed at a random GFXHOST_KILL_* point. Each process logs a save only once it returned, so
// the log holds what was saved before a completed rename. Afterwards: every SPIR-V entry on disk verifies (its key,
// length and checksum) and holds its key's bytes; every logged entry is there; every logged pipeline record is in
// its game's pipeline file, which verifies; every logged seen record is in its game's seen list (a torn line
// from a kill mid-flush is only a line that doesn't parse); no temporary file remains after a run's housekeeping, and no lock is
// held. Plus: a driver-affecting environment variable gets its own driver folder. (Pruning one game's file leaves
// the other's: tests/b2lib t_lib_cache_prune_per_game.) White-box: links the testing library's internals, and runs
// its pipeline merges through the store's test codec (lavapipe keeps nothing in a VkPipelineCache, D32).
// SPDX-License-Identifier: MIT
#include "b2.h"
#include "api.h"

#include <sys/file.h>
#include <sys/wait.h>

#define EXPECTF(c, ...) do { if (!(c)) { th__report(__FILE__, __LINE__, __VA_ARGS__); th__soft_failures++; } } while (0)

#define PROCS 4
#define ROUNDS 5
#define SAVES 100   // per process per round: 500 each

static uint64_t rng_next(uint64_t *s) {   // xorshift64*
    *s ^= *s >> 12, *s ^= *s << 25, *s ^= *s >> 27;
    return *s * 2685821657736338717ull;
}
static void entry_data(const uint8_t key[16], uint8_t *out, uint32_t *len) {   // an entry's bytes from its key
    *len = 64 + (uint32_t)(key[0] | key[1] << 8) % 4032;
    for (uint32_t i = 0; i < *len; i++) out[i] = (uint8_t)(key[i % 16] * 31u + i);
}
static void rec_of(uint8_t r[16], uint32_t proc, uint32_t round, uint32_t i) {
    memset(r, 0, 16);
    r[0] = 0xc5, r[1] = (uint8_t)proc, r[2] = (uint8_t)round;
    memcpy(r + 4, &i, 4);
}
static void hexs(char *out, const uint8_t *p, int n) {
    for (int i = 0; i < n; i++) sprintf(out + 2 * i, "%02x", p[i]);
}
static int unhex(const char *s, uint8_t *p, int n) {
    for (int i = 0; i < n; i++) {
        unsigned v;
        if (sscanf(s + 2 * i, "%2x", &v) != 1) return -1;
        p[i] = (uint8_t)v;
    }
    return 0;
}

static void setup_env(B2Env *e, const char *root, uint8_t game) {
    b2_env_init(e, B2_SYNC | B2_KEEP_DIR);
    rmdir(e->root);
    snprintf(e->root, sizeof e->root, "%s", root);
    e->cfg.game_id_len = 1;
    e->cfg.game_id[0] = game;
}

// one process of one round; exits 0, or 86 at its kill point
static void worker(const char *root, const char *logdir, uint32_t p, uint32_t round, uint32_t kill_point,
                   uint32_t kill_after, uint64_t seed) {
    B2Env e;
    setup_env(&e, root, (uint8_t)(p % 2 + 1));
    GfxhostFault f = { .size = sizeof f, .point = GFXHOST_FAULT_KILL, .arg = kill_point, .after_n = kill_after,
                       .count = 1 };
    if (kill_point) e.test.faults = &f, e.test.fault_count = 1;
    GfxhostInstance *inst = NULL;
    if (gfxhost_create(&e.cfg, &inst) != GFXHOST_OK) _exit(2);
    gfxhost__cache_prune(inst, 0);   // the run's housekeeping (the I/O thread's, inline: SYNC_WORKERS)
    char lp[400];
    snprintf(lp, sizeof lp, "%s/log-%u", logdir, p);
    int log = open(lp, O_WRONLY | O_CREAT | O_APPEND, 0600);
    if (log < 0) _exit(3);
    uint64_t s = seed | 1;
    inst->pct_on = 1;
    inst->pct = malloc(SAVES * 16), inst->pct_len = 0;
    static uint8_t data[4096];
    for (uint32_t i = 0; i < SAVES; i++) {
        char line[80];
        uint64_t op = rng_next(&s) % 8;
        if (op == 0) {   // (D37) a seen-list record, flushed: the hash and key random, a vertex stage
            uint8_t key[16];
            uint64_t h = rng_next(&s) | 1;
            for (int k = 0; k < 16; k += 8) {
                uint64_t v = rng_next(&s);
                memcpy(key + k, &v, 8);
            }
            gfxhost__seen_note(inst, GFXHOST_STAGE_VS, h, 0, key);
            if (gfxhost__seen_flush(inst, 0) != 0) continue;
            char hk[33];
            hexs(hk, key, 16);
            snprintf(line, sizeof line, "N %u %016llx %s\n", p % 2 + 1, (unsigned long long)h, hk);
        } else if (op <= 2) {   // a pipeline merge: this run's records so far
            rec_of(inst->pct + inst->pct_len, p, round, i);
            inst->pct_len += 16;
            if (gfxhost__pcache_save(inst, 0, "cache_stress") != GFXHOST_OK) continue;
            char h[33];
            hexs(h, inst->pct + inst->pct_len - 16, 16);
            snprintf(line, sizeof line, "P %u %s\n", p % 2 + 1, h);
        } else {
            uint8_t key[16];
            for (int k = 0; k < 16; k += 8) {
                uint64_t v = rng_next(&s);
                memcpy(key + k, &v, 8);
            }
            uint32_t len;
            entry_data(key, data, &len);
            if (gfxhost__spirv_put(inst, key, data, len) != 0) continue;
            char h[33];
            hexs(h, key, 16);
            snprintf(line, sizeof line, "S %s\n", h);
        }
        if (write(log, line, strlen(line)) != (ssize_t)strlen(line)) _exit(3);
    }
    close(log);
    _exit(gfxhost_destroy(inst, 0, 0) == GFXHOST_OK ? 0 : 4);
}

static unsigned g_kills[8];
static void count_tmp(const char *dir, unsigned *temps) {
    DIR *d = opendir(dir);
    if (!d) return;
    char p[1024];
    for (struct dirent *de; (de = readdir(d)) != NULL;) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        snprintf(p, sizeof p, "%s/%s", dir, de->d_name);
        struct stat st;
        if (lstat(p, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) count_tmp(p, temps);
        else if (strstr(de->d_name, ".tmp-")) {
            *temps += 1;
            th__report(__FILE__, __LINE__, "a temporary file remains: %s", p);
        } else if (strstr(de->d_name, ".lock")) {
            int fd = open(p, O_RDWR | O_CLOEXEC);
            if (fd >= 0) {
                if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
                    th__report(__FILE__, __LINE__, "a lock is still held: %s", p);
                    th__soft_failures++;
                }
                close(fd);
            }
        }
    }
    closedir(d);
}

static void cache_stress_four_processes(void) {
    B2Env e;
    b2_env_init(&e, B2_SYNC | B2_KEEP_DIR);
    char root[300], logdir[300];
    snprintf(root, sizeof root, "%s/root", e.root);
    snprintf(logdir, sizeof logdir, "%s", e.root);
    CHECK(mkdir(root, 0700) == 0);
    uint64_t s = 0x9e3779b97f4a7c15ull ^ (uint64_t)time(NULL);
    fprintf(stderr, "    seed %#llx\n", (unsigned long long)s);
    static const uint32_t points[5] = { GFXHOST_KILL_AFTER_TEMP_WRITE, GFXHOST_KILL_AFTER_RENAME, GFXHOST_KILL_MID_MERGE,
                                        GFXHOST_KILL_IN_DESTROY, GFXHOST_KILL_MID_SEEN_FLUSH };
    unsigned killed = 0;
    for (uint32_t round = 0; round < ROUNDS; round++) {
        uint32_t victim = (uint32_t)(rng_next(&s) % PROCS), point = points[rng_next(&s) % 5];
        uint32_t after = point == GFXHOST_KILL_IN_DESTROY ? 0 : (uint32_t)(rng_next(&s) % (point == GFXHOST_KILL_MID_MERGE ||
                                                                                              point == GFXHOST_KILL_MID_SEEN_FLUSH ? 10 : 40));
        pid_t pid[PROCS];
        for (uint32_t p = 0; p < PROCS; p++) {
            uint64_t seed = rng_next(&s);
            pid[p] = fork();
            CHECK(pid[p] >= 0);
            if (pid[p] == 0) worker(root, logdir, p, round, p == victim ? point : 0, after, seed);
        }
        for (uint32_t p = 0; p < PROCS; p++) {
            int st = 0;
            CHECK(waitpid(pid[p], &st, 0) == pid[p]);
            int code = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
            if (p == victim) {
                EXPECTF(code == (int)GFXHOST_KILL_EXIT_CODE || code == 0, "round %u: process %u (kill point %u after %u) "
                        "exited %d", round, p, point, after, code);
                if (code == (int)GFXHOST_KILL_EXIT_CODE) killed++, g_kills[point]++;
            } else {
                EXPECTF(code == 0, "round %u: process %u exited %d", round, p, code);
            }
        }
    }
    fprintf(stderr, "    %u of %u rounds killed a process (after temp %u, after rename %u, mid merge %u, in destroy %u, "
            "mid seen flush %u)\n", killed, ROUNDS, g_kills[1], g_kills[2], g_kills[3], g_kills[5], g_kills[4]);
    EXPECT(killed >= 3);   // (a kill point past a process's last reach doesn't fire)
    // game 2's seen list, read by a run of game 2 (one instance a process: copied, then that run ends)
    B2Env v2;
    setup_env(&v2, root, 2);
    GfxhostInstance *inst2 = b2_create(&v2);
    uint32_t g2_count = inst2->seen_count;
    GfxhostSeen *g2_seen = malloc((g2_count + 1) * sizeof *g2_seen);
    CHECK(g2_seen);
    memcpy(g2_seen, inst2->seen, g2_count * sizeof *g2_seen);
    CHECK_RES(gfxhost_destroy(inst2, 0, 0), GFXHOST_OK);
    v2.inst = NULL;
    // the check, from one more run (game 1): its housekeeping first
    B2Env v;
    setup_env(&v, root, 1);
    GfxhostInstance *inst = b2_create(&v);
    gfxhost__cache_prune(inst, 0);
    // every entry on disk verifies and holds its key's bytes
    char sp[400];
    snprintf(sp, sizeof sp, "%s/v%u/spirv", root, GFXHOST_CACHE_FORMAT);
    unsigned entries = 0, bad = 0;
    DIR *d = opendir(sp);
    CHECK(d);
    static uint8_t want[4096];
    for (struct dirent *de; (de = readdir(d)) != NULL;) {
        if (de->d_name[0] == '.') continue;
        char sub[700];
        snprintf(sub, sizeof sub, "%s/%s", sp, de->d_name);
        DIR *d2 = opendir(sub);
        if (!d2) continue;
        for (struct dirent *f; (f = readdir(d2)) != NULL;) {
            if (strlen(f->d_name) != 36 || strcmp(f->d_name + 32, ".spv")) continue;
            uint8_t key[16];
            CHECK_EQ(unhex(f->d_name, key, 16), 0);
            void *out = NULL;
            uint64_t len = 0;
            uint32_t wl;
            entry_data(key, want, &wl);
            if (gfxhost__spirv_get(inst, key, &out, &len) != 0 || len != wl || memcmp(out, want, wl)) {
                bad++;
                th__report(__FILE__, __LINE__, "entry %s doesn't verify", f->d_name);
            }
            gfxhost__free(out);
            entries++;
        }
        closedir(d2);
    }
    closedir(d);
    EXPECT_EQ(bad, 0);
    // every logged save is there
    char pf[2][GFXHOST_CACHE_PATH_MAX + 32];
    snprintf(pf[0], sizeof pf[0], "%s/pipelines-id-01.bin", inst->driver_dir);
    snprintf(pf[1], sizeof pf[1], "%s/pipelines-id-02.bin", inst->driver_dir);
    void *pd[2] = { NULL, NULL };
    size_t pl[2] = { 0, 0 };
    for (int g = 0; g < 2; g++) EXPECTF(gfxhost__pcache_read(inst, pf[g], &pd[g], &pl[g], 0) == 0, "%s doesn't verify", pf[g]);
    GfxhostSeen *gs[2] = { inst->seen, g2_seen };
    uint32_t gn[2] = { inst->seen_count, g2_count };
    unsigned logged_s = 0, logged_p = 0, logged_n = 0, missing = 0;
    for (uint32_t p = 0; p < PROCS; p++) {
        char lp[400], line[128];
        snprintf(lp, sizeof lp, "%s/log-%u", logdir, p);
        FILE *f = fopen(lp, "r");
        CHECK(f);
        while (fgets(line, sizeof line, f)) {
            uint8_t k[16];
            unsigned g = 0;
            if (line[0] == 'S' && !unhex(line + 2, k, 16)) {
                logged_s++;
                void *out = NULL;
                uint64_t len = 0;
                if (gfxhost__spirv_get(inst, k, &out, &len) != 0) missing++, th__report(__FILE__, __LINE__, "saved entry missing: %s", line);
                gfxhost__free(out);
            } else if (line[0] == 'N' && sscanf(line + 2, "%u", &g) == 1 && g >= 1 && g <= 2 && !unhex(line + 21, k, 16)) {
                logged_n++;
                unsigned long long h = strtoull(line + 4, NULL, 16);
                int found = 0;
                for (uint32_t i = 0; i < gn[g - 1] && !found; i++)
                    found = gs[g - 1][i].hash == h && !memcmp(gs[g - 1][i].key, k, 16);
                if (!found) missing++, th__report(__FILE__, __LINE__, "seen record missing: %s", line);
            } else if (line[0] == 'P' && sscanf(line + 2, "%u", &g) == 1 && g >= 1 && g <= 2 && !unhex(line + 4, k, 16)) {
                logged_p++;
                int found = 0;
                for (size_t i = 0; pd[g - 1] && i + 16 <= pl[g - 1] && !found; i += 16)
                    found = !memcmp((uint8_t *)pd[g - 1] + i, k, 16);
                if (!found) missing++, th__report(__FILE__, __LINE__, "saved pipeline record missing: %s", line);
            }
        }
        fclose(f);
    }
    free(pd[0]), free(pd[1]);
    fprintf(stderr, "    %u entries on disk; %u SPIR-V saves, %u pipeline merges and %u seen records logged\n", entries,
            logged_s, logged_p, logged_n);
    EXPECT_EQ(missing, 0);
    EXPECT(logged_s > PROCS * ROUNDS * SAVES * 3 / 8 && logged_p > PROCS * ROUNDS * SAVES / 8 && logged_n > PROCS * ROUNDS * SAVES / 16);
    free(g2_seen);
    unsigned temps = 0;
    count_tmp(root, &temps);   // no temporary file, no lock held
    EXPECT_EQ(temps, 0);
    b2_destroy(&v);
    b2_rmrf(e.root);
}

static void cache_stress_driver_override(void) {   // F4.9: a driver-affecting variable gets its own driver folder
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    char dir[2][GFXHOST_CACHE_PATH_MAX];
    for (int k = 0; k < 2; k++) {
        int fds[2];
        CHECK(pipe(fds) == 0);
        pid_t pid = fork();
        CHECK(pid >= 0);
        if (pid == 0) {   // (in a child: the variable stays out of this process)
            if (k) setenv("LVP_CACHE_STRESS_OVERRIDE", "1", 1);
            GfxhostInstance *inst = NULL;
            if (gfxhost_create(&e.cfg, &inst) != GFXHOST_OK) _exit(2);
            ssize_t w = write(fds[1], inst->driver_dir, strlen(inst->driver_dir) + 1);
            _exit(w > 0 && gfxhost_destroy(inst, 0, 0) == GFXHOST_OK ? 0 : 3);
        }
        memset(dir[k], 0, sizeof dir[k]);
        CHECK(read(fds[0], dir[k], sizeof dir[k] - 1) > 0);
        int st = 0;
        CHECK(waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0);
        close(fds[0]), close(fds[1]);
    }
    EXPECTF(strcmp(dir[0], dir[1]) != 0, "LVP_* set and unset share the driver folder %s", dir[0]);
    b2_destroy(&e);
}

static const th_case cases[] = {
    TH_CASE(cache_stress_four_processes, "F4.9 tests/cache_stress: 4 processes x 500 saves, kills; D35"),
    TH_CASE(cache_stress_driver_override, "F4.9 a driver override gets its own driver folder; D35"),
};
TH_MAIN(cases)
