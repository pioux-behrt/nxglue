// SPDX-License-Identifier: MIT
// Shader preparation guards: the in-flight guard, the skip and heavy lists, the memory gate (shader_guard.h).
#include <fcntl.h>
#include <inttypes.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "shader_guard.h"
#include "shader_prep.h"
#include "host.h"

__thread uint64_t shader_guard_cur;

uint64_t shader_guard_key(char kind, uint64_t vs, uint64_t fs) {
    uint64_t w[3] = {(uint64_t)(unsigned char)kind, vs, kind == 'C' ? 0 : fs};
    uint64_t k = shader_code_hash((const uint8_t *)w, sizeof w);
    return k ? k : 1;
}

bool shader_guard_on(void) {
    static int v = -1;
    if (v < 0) v = gfxhost__env_on("NXGLUE_DEBUG_FEATURE:shader_guard", 1);
    return v;
}

// ---- the lists (under g_lock)
typedef struct { uint64_t key; uint32_t v; } GuardEnt;  // skip: v = order added; heavy: v = ms
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static GuardEnt g_skip[SHADER_GUARD_SKIP_MAX], g_heavy[SHADER_GUARD_HEAVY_MAX], g_susp[SHADER_GUARD_SLOTS];
static int g_nskip, g_nheavy, g_nsusp;
static uint32_t g_skip_seq;
static bool g_open, g_dirty;
static char g_driver[512], g_lib[256];
static int g_fd = -1;  // the in-flight file
static _Atomic uint64_t g_slots_used;  // bit s: slot s taken
static atomic_int g_crash_n, g_builds;

static int find(const GuardEnt *t, int n, uint64_t key) {
    for (int i = 0; i < n; i++) if (t[i].key == key) return i;
    return -1;
}
static void skip_add(uint64_t key) {  // (g_lock)
    if (find(g_skip, g_nskip, key) >= 0) return;
    if (g_nskip == SHADER_GUARD_SKIP_MAX) {  // (the oldest goes)
        int o = 0;
        for (int i = 1; i < g_nskip; i++) if (g_skip[i].v < g_skip[o].v) o = i;
        g_skip[o] = g_skip[--g_nskip];
    }
    g_skip[g_nskip++] = (GuardEnt){key, ++g_skip_seq};
    g_dirty = true;
}

static void lists_read(void) {  // (g_lock) the file, if its driver is this one
    FILE *f = fopen(SHADER_GUARD_FILE, "rb");
    if (!f) return;
    char line[700], drv[512] = "", lib[256] = "";
    bool ok = fgets(line, sizeof line, f) && !strncmp(line, SHADER_GUARD_MAGIC, strlen(SHADER_GUARD_MAGIC));
    int nskip = 0, nheavy = 0, nsusp = 0;
    GuardEnt skip[SHADER_GUARD_SKIP_MAX], heavy[SHADER_GUARD_HEAVY_MAX], susp[SHADER_GUARD_SLOTS];
    while (ok && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *e;
        if (!strncmp(line, "driver ", 7)) snprintf(drv, sizeof drv, "%s", line + 7);
        else if (!strncmp(line, "lib ", 4)) snprintf(lib, sizeof lib, "%s", line + 4);
        else if (!strncmp(line, "skip ", 5) && nskip < SHADER_GUARD_SKIP_MAX) {
            uint64_t k = strtoull(line + 5, &e, 16);
            if (k) skip[nskip] = (GuardEnt){k, (uint32_t)nskip + 1}, nskip++;
        } else if (!strncmp(line, "heavy ", 6) && nheavy < SHADER_GUARD_HEAVY_MAX) {
            uint64_t k = strtoull(line + 6, &e, 16);
            if (k) heavy[nheavy++] = (GuardEnt){k, (uint32_t)strtoul(e, NULL, 10)};
        } else if (!strncmp(line, "suspect ", 8) && nsusp < SHADER_GUARD_SLOTS) {
            uint64_t k = strtoull(line + 8, &e, 16);
            if (k) susp[nsusp++] = (GuardEnt){k, 0};
        }
    }
    fclose(f);
    if (!ok) return;
    if (strcmp(drv, g_driver)) {
        if (nskip || nheavy)
            LOG("[shader] guard: another GPU or driver than the lists' (%s): skip list (%d) and heavy list (%d) start empty\n",
                SHADER_GUARD_FILE, nskip, nheavy);
        g_dirty = true;
        return;
    }
    memcpy(g_heavy, heavy, sizeof *heavy * (size_t)nheavy), g_nheavy = nheavy;
    if (strcmp(lib, g_lib)) {
        if (nskip) LOG("[shader] guard: a new library build (%s): the %d skipped records are tried again\n", g_lib, nskip);
        g_dirty = true;
        return;
    }
    memcpy(g_skip, skip, sizeof *skip * (size_t)nskip), g_nskip = nskip, g_skip_seq = (uint32_t)nskip;
    memcpy(g_susp, susp, sizeof *susp * (size_t)nsusp), g_nsusp = nsusp;
}

static int ent_by_v(const void *a, const void *b) {
    uint32_t x = ((const GuardEnt *)a)->v, y = ((const GuardEnt *)b)->v;
    return x < y ? -1 : x > y;
}
static void lists_write(void) {  // (g_lock)
    size_t cap = 256 + strlen(g_driver) + strlen(g_lib) + (size_t)(g_nskip + g_nheavy + g_nsusp) * 40, n = 0;
    char *t = malloc(cap);
    if (!t) return;
    n += (size_t)snprintf(t + n, cap - n, "%s\ndriver %s\nlib %s\n", SHADER_GUARD_MAGIC, g_driver, g_lib);
    // (the skip list oldest first: the order they were added is the order read back)
    GuardEnt sk[SHADER_GUARD_SKIP_MAX];
    memcpy(sk, g_skip, sizeof *sk * (size_t)g_nskip);
    qsort(sk, (size_t)g_nskip, sizeof *sk, ent_by_v);
    for (int i = 0; i < g_nskip; i++) n += (size_t)snprintf(t + n, cap - n, "skip %016" PRIx64 "\n", sk[i].key);
    for (int i = 0; i < g_nheavy; i++) n += (size_t)snprintf(t + n, cap - n, "heavy %016" PRIx64 " %u\n", g_heavy[i].key, g_heavy[i].v);
    for (int i = 0; i < g_nsusp; i++) n += (size_t)snprintf(t + n, cap - n, "suspect %016" PRIx64 "\n", g_susp[i].key);
    if (n < cap && shader_cache_write(SHADER_GUARD_FILE, t, n)) g_dirty = false;
    free(t);
}

void shader_guard_open(const char *driver, const char *lib) {
    if (!shader_guard_on()) return;
    pthread_mutex_lock(&g_lock);
    if (g_open) { pthread_mutex_unlock(&g_lock); return; }
    g_open = true;
    snprintf(g_driver, sizeof g_driver, "%s", driver ? driver : "");
    snprintf(g_lib, sizeof g_lib, "%s", lib ? lib : "");
    for (char *p = g_driver; *p; p++) if (*p == '\n' || *p == '\r') *p = ' ';
    for (char *p = g_lib; *p; p++) if (*p == '\n' || *p == '\r') *p = ' ';
    lists_read();
    // the last run's slots: a build it never finished
    mkdir("cache", 0777);
    g_fd = open(SHADER_INFLIGHT_FILE, O_RDWR | O_CREAT | O_CLOEXEC, 0666);
    uint64_t slot[SHADER_GUARD_SLOTS] = {0};
    int found = 0;
    if (g_fd >= 0) {
        ssize_t got = pread(g_fd, slot, sizeof slot, 0);
        uint64_t keys[SHADER_GUARD_SLOTS];  // (the records in flight: a record's translation and its jobs share a key)
        int nk = 0;
        for (int s = 0; got > 0 && s < (int)(got / 8); s++) {
            if (!slot[s]) continue;
            int j = 0;
            while (j < nk && keys[j] != slot[s]) j++;
            if (j == nk) keys[nk++] = slot[s];
        }
        found = nk;
        // One record in flight: that build ended the run, it is left to first use. More than one (builds at once): which
        // one did it is not known; each becomes a suspect, built alone and first at the next preparation (so a suspect
        // that ends a run again is the only one in flight, and goes to the skip list then)
        for (int j = 0; j < nk; j++) {
            if (find(g_skip, g_nskip, keys[j]) >= 0) continue;
            if (nk == 1) {
                skip_add(keys[j]);
                int si = find(g_susp, g_nsusp, keys[j]);
                if (si >= 0) g_susp[si] = g_susp[--g_nsusp];
                LOG("[shader] guard: the last run stopped while building record %016" PRIx64 ": left to first use from now on "
                    "(skip list %d of %d, %s; tried again after a driver or library update)\n", keys[j], g_nskip,
                    SHADER_GUARD_SKIP_MAX, SHADER_GUARD_FILE);
            } else if (find(g_susp, g_nsusp, keys[j]) < 0 && g_nsusp < SHADER_GUARD_SLOTS) {
                g_susp[g_nsusp++] = (GuardEnt){keys[j], 0};
                g_dirty = true;
            }
        }
        if (nk > 1)
            LOG("[shader] guard: the last run stopped with %d records building at once: each is built alone and first now "
                "(%d suspects; one that stops a run alone is left to first use)\n", nk, g_nsusp);
        memset(slot, 0, sizeof slot);
        if (pwrite(g_fd, slot, sizeof slot, 0) != (ssize_t)sizeof slot) LOG("[shader] guard: %s not writable\n", SHADER_INFLIGHT_FILE);
    } else LOG("[shader] guard: %s not writable: builds not tracked\n", SHADER_INFLIGHT_FILE);
    if (g_dirty) lists_write();
    LOG("[shader] guard: skip list %d, heavy list %d, suspects %d (%s)%s\n", g_nskip, g_nheavy, g_nsusp, SHADER_GUARD_FILE,
        found ? ", the last run stopped mid-build" : "");
    const char *c = gfxhost__getenv("NXGLUE_DEBUG_TEST:prep_crash");
    if (c && atoi(c) > 0) {
        atomic_store(&g_crash_n, atoi(c));
        LOG("[shader] guard: NXGLUE_DEBUG_TEST=prep_crash=%d: build %d of the preparation crashes the process (test)\n", atoi(c), atoi(c));
    }
    pthread_mutex_unlock(&g_lock);
}

bool shader_guard_skipped(uint64_t key) {
    pthread_mutex_lock(&g_lock);
    bool r = find(g_skip, g_nskip, key) >= 0;
    pthread_mutex_unlock(&g_lock);
    return r;
}
uint32_t shader_guard_heavy_ms(uint64_t key) {
    pthread_mutex_lock(&g_lock);
    int i = find(g_heavy, g_nheavy, key);
    uint32_t r = i >= 0 ? g_heavy[i].v : 0;
    pthread_mutex_unlock(&g_lock);
    return r;
}
bool shader_guard_suspect(uint64_t key) {
    pthread_mutex_lock(&g_lock);
    bool r = find(g_susp, g_nsusp, key) >= 0;
    pthread_mutex_unlock(&g_lock);
    return r;
}
void shader_guard_suspects_done(void) {
    pthread_mutex_lock(&g_lock);
    if (g_nsusp) {
        LOG("[shader] guard: %d suspects built alone without stopping the run: cleared\n", g_nsusp);
        g_nsusp = 0, g_dirty = true;
    }
    pthread_mutex_unlock(&g_lock);
}
int shader_guard_suspect_count(void) { pthread_mutex_lock(&g_lock); int n = g_nsusp; pthread_mutex_unlock(&g_lock); return n; }
int shader_guard_heavy_count(void) { pthread_mutex_lock(&g_lock); int n = g_nheavy; pthread_mutex_unlock(&g_lock); return n; }
int shader_guard_skip_count(void) { pthread_mutex_lock(&g_lock); int n = g_nskip; pthread_mutex_unlock(&g_lock); return n; }

int shader_guard_begin(uint64_t key) {
    if (!key || g_fd < 0) return -1;
    uint64_t used = atomic_load(&g_slots_used);
    int s;
    for (;;) {
        s = used == ~0ull ? -1 : __builtin_ctzll(~used);
        if (s < 0 || s >= SHADER_GUARD_SLOTS) return -1;
        if (atomic_compare_exchange_weak(&g_slots_used, &used, used | (1ull << s))) break;
    }
    if (pwrite(g_fd, &key, 8, (off_t)s * 8) != 8) { atomic_fetch_and(&g_slots_used, ~(1ull << s)); return -1; }
    int n = atomic_fetch_add(&g_builds, 1) + 1, c = atomic_load(&g_crash_n);
    if (c && n == c) {
        LOG("[shader] guard: NXGLUE_DEBUG_TEST=prep_crash: crashing in build %d (record %016" PRIx64 ")\n", n, key);
        fflush(stderr);
        signal(SIGSEGV, SIG_DFL);  // (not the runtime's own fault handler: the default, a core-dumping crash)
        raise(SIGSEGV);
    }
    return s;
}
void shader_guard_end(int slot) {
    if (slot < 0 || g_fd < 0) return;
    uint64_t z = 0;
    if (pwrite(g_fd, &z, 8, (off_t)slot * 8) != 8) {}
    atomic_fetch_and(&g_slots_used, ~(1ull << slot));
}

void shader_guard_build_ms(uint64_t key, uint32_t ms) {
    if (!key || ms < SHADER_GUARD_HEAVY_MS || !shader_guard_on()) return;
    pthread_mutex_lock(&g_lock);
    if (!g_open) { pthread_mutex_unlock(&g_lock); return; }
    int i = find(g_heavy, g_nheavy, key);
    if (i >= 0) { if (ms > g_heavy[i].v) g_heavy[i].v = ms, g_dirty = true; }
    else if (g_nheavy < SHADER_GUARD_HEAVY_MAX) {
        g_heavy[g_nheavy++] = (GuardEnt){key, ms};
        g_dirty = true;
        static int nlog;
        if (nlog++ < 16) LOG("[shader] guard: record %016" PRIx64 " took %u ms: heavy (built first and alone next time)\n", key, ms);
    }
    pthread_mutex_unlock(&g_lock);
}

void shader_guard_save(void) {
    pthread_mutex_lock(&g_lock);
    if (g_open && g_dirty) lists_write();
    pthread_mutex_unlock(&g_lock);
}

void shader_guard_clean_exit(void) {
    shader_guard_save();
    if (g_fd < 0) return;
    uint64_t slot[SHADER_GUARD_SLOTS] = {0};
    if (pwrite(g_fd, slot, sizeof slot, 0) != (ssize_t)sizeof slot) {}
}

// ---- memory gate
int64_t shader_mem_meminfo_mb(const char *text) {
    const char *p = text ? strstr(text, "MemAvailable:") : NULL;
    if (!p) return -1;
    return strtoll(p + 13, NULL, 10) / 1024;
}

int shader_mem_slots(const ShaderMem *m, int cap, int64_t floor_mb, int64_t per_build_mb) {
    if (cap < 1) cap = 1;
    int n = cap;
    if (m->avail_mb >= 0) {
        if (m->avail_mb < floor_mb) return 0;
        int64_t k = per_build_mb > 0 ? (m->avail_mb - floor_mb) / per_build_mb : cap;
        if (k < 1) k = 1;
        if (k < n) n = (int)k;
    }
    if (m->maps >= 0 && m->map_max > 0) {
        int64_t room = m->map_max - m->maps - SHADER_MEM_MAPS_RESERVE;
        if (room < 0) return 0;
        int64_t k = room / SHADER_MEM_MAPS_PER_BUILD;
        if (k < 1) k = 1;
        if (k < n) n = (int)k;
    }
    return n;
}

#ifdef __linux__
static char *slurp(const char *path, size_t max) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char *t = malloc(max + 1);
    size_t n = t ? fread(t, 1, max, f) : 0;
    fclose(f);
    if (t) t[n] = 0;
    return t;
}
static int64_t read_num(const char *path) {  // a cgroup file holding one number ("max": -1)
    char *t = slurp(path, 64);
    int64_t v = t && t[0] >= '0' && t[0] <= '9' ? strtoll(t, NULL, 10) : -1;
    free(t);
    return v;
}
static int64_t cgroup_room_mb(void) {  // the least room of the process's cgroup and its parents (v2); -1: no limit
    char *cg = slurp("/proc/self/cgroup", 4096);
    if (!cg) return -1;
    char *p = strstr(cg, "0::");
    int64_t best = -1;
    if (p) {
        p += 3;
        p[strcspn(p, "\n")] = 0;
        char path[1200];
        for (;;) {
            snprintf(path, sizeof path, "/sys/fs/cgroup%s/memory.max", p);
            int64_t mx = read_num(path);
            if (mx > 0) {
                snprintf(path, sizeof path, "/sys/fs/cgroup%s/memory.current", p);
                int64_t cur = read_num(path);
                snprintf(path, sizeof path, "/sys/fs/cgroup%s/memory.stat", p);
                char *st = slurp(path, 8192), *q = st ? strstr(st, "\ninactive_file ") : NULL;
                int64_t inact = q ? strtoll(q + 15, NULL, 10) : 0;
                free(st);
                if (cur >= 0) {
                    int64_t room = (mx - cur + inact) / 1048576;
                    if (room < 0) room = 0;
                    if (best < 0 || room < best) best = room;
                }
            }
            char *s = strrchr(p, '/');
            if (!s || s == p) { if (p[0] && strcmp(p, "/")) { p = "/"; continue; } break; }
            *s = 0;
        }
    }
    free(cg);
    return best;
}
void shader_mem_read(ShaderMem *m) {
    char *mi = slurp("/proc/meminfo", 8192);
    m->avail_mb = shader_mem_meminfo_mb(mi);
    free(mi);
    m->cg_room_mb = cgroup_room_mb();
    if (m->cg_room_mb >= 0 && (m->avail_mb < 0 || m->cg_room_mb < m->avail_mb)) m->avail_mb = m->cg_room_mb;
    static int64_t map_max = -2;
    if (map_max == -2) map_max = read_num("/proc/sys/vm/max_map_count");
    m->map_max = map_max;
    m->maps = -1;
    FILE *f = fopen("/proc/self/maps", "rb");
    if (f) {
        char buf[65536];
        size_t n;
        int64_t lines = 0;
        while ((n = fread(buf, 1, sizeof buf, f)) > 0)
            for (size_t i = 0; i < n; i++) lines += buf[i] == '\n';
        fclose(f);
        m->maps = lines;
    }
}
#else
void shader_mem_read(ShaderMem *m) { m->avail_mb = m->cg_room_mb = m->maps = m->map_max = -1; }
#endif

static double gate_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

int shader_memgate(int cap) {
    static double t_read = -1e9, t_paused, t_logged = -1e9;
    static ShaderMem m;
    static int last = -1;
    static bool paused;
    const int64_t floor_mb = SHADER_MEM_FLOOR_MB, per_mb = SHADER_MEM_BUILD_MB;
    double now = gate_ms();
    if (now - t_read >= 500) { shader_mem_read(&m); t_read = now; }
    int n = shader_mem_slots(&m, cap, floor_mb, per_mb);
    if (!n && !paused) {
        paused = true, t_paused = now;
        LOG("[shader] memgate: %" PRId64 " MB available%s, under the floor %" PRId64 " MB (maps %" PRId64 " of %" PRId64 "): "
            "preparation paused\n", m.avail_mb, m.cg_room_mb >= 0 && m.cg_room_mb == m.avail_mb ? " (cgroup limit)" : "",
            floor_mb, m.maps, m.map_max);
    } else if (n && paused) {
        paused = false;
        LOG("[shader] memgate: %" PRId64 " MB available: preparation goes on after %.1f s\n", m.avail_mb, (now - t_paused) / 1e3);
    }
    if (n && n != last && (n < cap || last >= 0) && now - t_logged >= 10000) {
        t_logged = now;
        LOG("[shader] memgate: %d builds at once of %d (%" PRId64 " MB available%s, floor %" PRId64 " MB, %" PRId64 " MB a build; "
            "maps %" PRId64 " of %" PRId64 ")\n", n, cap, m.avail_mb,
            m.cg_room_mb >= 0 && m.cg_room_mb == m.avail_mb ? " (cgroup limit)" : "", floor_mb, per_mb, m.maps, m.map_max);
    }
    if (n) last = n;
    return n;
}
