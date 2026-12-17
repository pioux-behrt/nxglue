// B2: thread placement as config data, and the gfxhost_threads list. Linux only (/proc/self/task).
// (B2: thread placement); CONTRACTS §1.4 (gfxhost_threads), §0 table, §6 (placements 16);
// (B2: placement as data, validated and copied; B3: applied), N5.4. The tests that read real
// threads run from B3 H4 (the worker pools); the render thread's are in t_os (C2).
// SPDX-License-Identifier: MIT
#include "b2.h"
#include <sched.h>
#include <sys/resource.h>
#include <sys/syscall.h>

static GfxhostThreadPlacement placement(uint32_t role) {
    GfxhostThreadPlacement p;
    memset(&p, 0, sizeof p);
    p.size = (uint32_t)sizeof p;
    p.role = role;
    p.priority = GFXHOST_PRIO_INHERIT;
    return p;
}

typedef struct List { uint32_t n; GfxhostThreadInfo t[256]; } List;
static void list_threads(GfxhostInstance *inst, List *l) {
    memset(l, 0, sizeof *l);
    l->n = gfxhost_threads(inst, l->t, 256);
    CHECKF(l->n > 0 && l->n <= 256, "gfxhost_threads returned %u", l->n);
}

// "Cpus_allowed_list" of a thread, e.g. "3" or "0-3"
static void cpus_allowed(uint64_t tid, char *out, size_t n) {
    char path[128], line[256];
    snprintf(path, sizeof path, "/proc/self/task/%" PRIu64 "/status", tid);
    FILE *f = fopen(path, "r");
    CHECKF(f != NULL, "%s: %s (os_tid not a thread of this process?)", path, strerror(errno));
    out[0] = 0;
    while (fgets(line, sizeof line, f))
        if (strncmp(line, "Cpus_allowed_list:", 18) == 0) {
            char *s = line + 18;
            while (*s == ' ' || *s == '\t') s++;
            s[strcspn(s, "\n")] = 0;
            snprintf(out, n, "%s", s);
        }
    fclose(f);
}
static long thread_nice(uint64_t tid) {   // field 19 of /proc/self/task/<tid>/stat
    char path[128], buf[1024];
    snprintf(path, sizeof path, "/proc/self/task/%" PRIu64 "/stat", tid);
    FILE *f = fopen(path, "r");
    CHECK(f != NULL);
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    char *s = strrchr(buf, ')');
    CHECK(s != NULL);
    s += 2;                                    // field 3 starts here
    for (int field = 3; field < 19; field++) {
        s = strchr(s, ' ');
        CHECK(s != NULL);
        s++;
    }
    return strtol(s, NULL, 10);
}
static int two_allowed_cpus(int *a, int *b) {
    cpu_set_t set;
    CPU_ZERO(&set);
    if (sched_getaffinity(0, sizeof set, &set) != 0) return 0;
    int found = 0;
    for (int c = 0; c < CPU_SETSIZE && found < 2; c++)
        if (CPU_ISSET(c, &set)) { if (found++ == 0) *a = c; else *b = c; }
    return found == 2;
}

static void t_threads_list(void) {   // §1.4 gfxhost_threads: total; first max records written;
    B2Env e;
    b2_env_init(&e, 0);
    GfxhostInstance *inst = b2_create(&e);
    uint32_t total = gfxhost_threads(inst, NULL, 0);
    CHECK(total > 0);                              // §0 table: a live instance has threads
    CHECK_EQ(b2_err_len(inst), 0);
    static List l;
    list_threads(inst, &l);
    CHECK_EQ(l.n, total);
    for (uint32_t i = 0; i < l.n; i++) {
        GfxhostThreadInfo *t = &l.t[i];
        EXPECT(t->role >= GFXHOST_ROLE_RENDER && t->role <= GFXHOST_ROLE_ENCODE);
        EXPECT(t->os_tid != 0);
        EXPECT(memchr(t->name, 0, sizeof t->name) != NULL);    // NUL-terminated within 16
        EXPECT_EQ(t->placement & ~(GFXHOST_PLACED_CPU_FAILED | GFXHOST_PLACED_PRIO_FAILED), 0);   // known bits only
        char cpus[64];
        cpus_allowed(t->os_tid, cpus, sizeof cpus);            // a live thread of this process
        for (uint32_t j = 0; j < i; j++) {
            EXPECT(t->os_tid != l.t[j].os_tid);
            if (t->role == l.t[j].role) EXPECT(t->index != l.t[j].index);   // index within the role
        }
    }
    // max smaller than the total: only max records written
    GfxhostThreadInfo two[2];
    memset(two, 0, sizeof two);
    two[0].size = two[1].size = (uint32_t)sizeof two[0];
    two[1].os_tid = 0xB2B2B2B2u;
    CHECK_EQ(gfxhost_threads(inst, two, 1), total);
    EXPECT(two[0].os_tid != 0);
    EXPECT_EQ(two[1].os_tid, 0xB2B2B2B2u);
    b2_destroy(&e);
}

// §0 table r5, §1.4, gfxhost_testing.h: no library thread -> 0 with last_error clear; §0 C1 output arrays
static void threads_none(unsigned opts) {
    B2Env e;
    b2_env_init(&e, opts);
    GfxhostInstance *inst = b2_create(&e);   // (the process's thread count is not checked: lavapipe has its own)
    b2_leave_error();
    EXPECT_EQ(gfxhost_threads(inst, NULL, 0), 0);
    EXPECT_EQ(b2_err_len(inst), 0);                        // success clears the last error
    GfxhostThreadInfo t[2];
    memset(t, 0xA5, sizeof t);                             // the caller sets nothing; nothing is written
    b2_leave_error();
    EXPECT_EQ(gfxhost_threads(inst, t, 2), 0);
    EXPECT_EQ(b2_err_len(inst), 0);
    EXPECT_EQ(t[0].size, 0xA5A5A5A5u);
    b2_destroy(&e);
}
static void t_threads_sync_mode(void) { threads_none(B2_SYNC); }

static void t_threads_failure_sets_error(void) {   // §0 table: failure is 0 with last error set
    EXPECT_EQ(gfxhost_threads(NULL, NULL, 0), 0);
    EXPECT(gfxhost_last_error(NULL, NULL, 0) > 0);
}

static void t_placement_cpu_mask_applied(void) {   //: applied inside each thread at start; F5.15
    int a = 0, b = 0;
    if (!two_allowed_cpus(&a, &b)) TH_SKIP("needs at least two CPUs in this process's affinity");
    B2Env e;
    b2_env_init(&e, 0);
    GfxhostThreadPlacement p[6];
    for (uint32_t r = 0; r < 6; r++) {
        p[r] = placement(GFXHOST_ROLE_RENDER + r);
        p[r].cpu_mask[b / 64] |= 1ull << (b % 64);           // every role on CPU b only
    }
    e.cfg.threads = p;
    e.cfg.thread_count = 6;
    GfxhostInstance *inst = b2_create(&e);
    static List l;
    list_threads(inst, &l);
    char want[16];
    snprintf(want, sizeof want, "%d", b);
    for (uint32_t i = 0; i < l.n; i++) {
        char cpus[64];
        cpus_allowed(l.t[i].os_tid, cpus, sizeof cpus);
        if (strcmp(cpus, want) != 0) {
            printf("    thread %s (role %u) on CPUs %s, placement says %s\n", l.t[i].name, l.t[i].role, cpus, want);
            th__soft_failures++;
        }
    }
    b2_destroy(&e);
}

static void t_placement_zero_mask_inherits(void) {   // GfxhostThreadPlacement: all-zero mask = the creator's affinity
    int a = 0, b = 0;
    if (!two_allowed_cpus(&a, &b)) TH_SKIP("needs at least two CPUs in this process's affinity");
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(a, &set);
    CHECK(sched_setaffinity(0, sizeof set, &set) == 0);      // the creating thread: CPU a only
    B2Env e;
    b2_env_init(&e, 0);
    GfxhostThreadPlacement p[6];
    for (uint32_t r = 0; r < 6; r++) p[r] = placement(GFXHOST_ROLE_RENDER + r);
    e.cfg.threads = p;
    e.cfg.thread_count = 6;
    GfxhostInstance *inst = b2_create(&e);
    static List l;
    list_threads(inst, &l);
    char want[16];
    snprintf(want, sizeof want, "%d", a);
    for (uint32_t i = 0; i < l.n; i++) {
        char cpus[64];
        cpus_allowed(l.t[i].os_tid, cpus, sizeof cpus);
        if (strcmp(cpus, want) != 0) {
            printf("    thread %s (role %u) on CPUs %s, creator on %s\n", l.t[i].name, l.t[i].role, cpus, want);
            th__soft_failures++;
        }
    }
    b2_destroy(&e);
}

// The values are relative to the creating thread's nice, so they lower it wherever the suite runs (a build slot at
// nice 19 included); a value the OS still refuses must be reported (§1.4 r10: best effort, GFXHOST_PLACED_PRIO_FAILED).
static void t_placement_priority(void) {   // GfxhostThreadPlacement.priority: nice value on POSIX; INHERIT unchanged
    B2Env e;
    b2_env_init(&e, 0);
    long creator = getpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid));
    long shader_nice = creator + 3 > 19 ? 19 : creator + 3, io_nice = creator + 5 > 19 ? 19 : creator + 5;
    GfxhostThreadPlacement p[6];
    for (uint32_t r = 0; r < 6; r++) p[r] = placement(GFXHOST_ROLE_RENDER + r);
    p[GFXHOST_ROLE_SHADER_WORKER - 1].priority = (int32_t)shader_nice;
    p[GFXHOST_ROLE_IO - 1].priority = (int32_t)io_nice;
    e.cfg.threads = p;
    e.cfg.thread_count = 6;
    GfxhostInstance *inst = b2_create(&e);
    static List l;
    list_threads(inst, &l);
    for (uint32_t i = 0; i < l.n; i++) {
        long want = l.t[i].role == GFXHOST_ROLE_SHADER_WORKER ? shader_nice : l.t[i].role == GFXHOST_ROLE_IO ? io_nice : creator;
        long got = thread_nice(l.t[i].os_tid);
        if (got != want && !(l.t[i].placement & GFXHOST_PLACED_PRIO_FAILED)) {
            printf("    thread %s (role %u) nice %ld, want %ld, and no GFXHOST_PLACED_PRIO_FAILED\n", l.t[i].name,
                   l.t[i].role, got, want);
            th__soft_failures++;
        }
    }
    b2_destroy(&e);
}

static void t_placement_worker_cap(void) {   // GfxhostThreadPlacement.max_threads: the cap for a worker role
    B2Env e;
    b2_env_init(&e, 0);
    GfxhostThreadPlacement p[2] = { placement(GFXHOST_ROLE_SHADER_WORKER), placement(GFXHOST_ROLE_PIPELINE_WORKER) };
    p[0].max_threads = 1;
    p[1].max_threads = 2;
    e.cfg.threads = p;
    e.cfg.thread_count = 2;
    GfxhostInstance *inst = b2_create(&e);
    static List l;
    list_threads(inst, &l);
    uint32_t shader = 0, pipeline = 0;
    for (uint32_t i = 0; i < l.n; i++) {
        shader += l.t[i].role == GFXHOST_ROLE_SHADER_WORKER;
        pipeline += l.t[i].role == GFXHOST_ROLE_PIPELINE_WORKER;
    }
    EXPECT(shader <= 1);
    EXPECT(pipeline <= 2);
    b2_destroy(&e);
}

static void t_placement_worker_count_from_mask(void) {   // §1.4 r5: max_threads 0: 1 .. one per CPU in the mask
    int a = 0, b = 0;
    if (!two_allowed_cpus(&a, &b)) TH_SKIP("needs at least two CPUs in this process's affinity");
    B2Env e;
    b2_env_init(&e, 0);
    GfxhostThreadPlacement p[1] = { placement(GFXHOST_ROLE_SHADER_WORKER) };
    p[0].cpu_mask[a / 64] |= 1ull << (a % 64);
    p[0].cpu_mask[b / 64] |= 1ull << (b % 64);
    e.cfg.threads = p;
    e.cfg.thread_count = 1;
    GfxhostInstance *inst = b2_create(&e);
    static List l;
    list_threads(inst, &l);
    uint32_t n = 0;
    for (uint32_t i = 0; i < l.n; i++) n += l.t[i].role == GFXHOST_ROLE_SHADER_WORKER;
    EXPECT(n >= 1 && n <= 2);
    b2_destroy(&e);
}

// §6 r6: GFXHOST_MAX_THREAD_PLACEMENTS = GFXHOST_THREAD_ROLE_COUNT (one per role); more is E_LIMIT, and a duplicate
// within the limit is E_INVALID. One more than the limit (all roles, then a repeat) is E_LIMIT (§0 precedence:
// E_LIMIT before content checks); every role once is accepted.
static void t_placement_limit(void) {
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostThreadPlacement p[GFXHOST_MAX_THREAD_PLACEMENTS + 1];
    for (uint32_t i = 0; i <= GFXHOST_MAX_THREAD_PLACEMENTS; i++)
        p[i] = placement(GFXHOST_ROLE_RENDER + i % GFXHOST_THREAD_ROLE_COUNT);
    e.cfg.threads = p;
    e.cfg.thread_count = GFXHOST_MAX_THREAD_PLACEMENTS + 1;
    b2_create_fails(&e, GFXHOST_E_LIMIT);
    p[GFXHOST_THREAD_ROLE_COUNT - 1] = placement(GFXHOST_ROLE_RENDER);   // at the limit, with a duplicate
    e.cfg.thread_count = GFXHOST_MAX_THREAD_PLACEMENTS;
    b2_create_fails(&e, GFXHOST_E_INVALID);
    p[GFXHOST_THREAD_ROLE_COUNT - 1] = placement(GFXHOST_ROLE_ENCODE);   // every role once
    GfxhostInstance *inst = b2_create(&e);
    CHECK(inst != NULL);
    b2_destroy(&e);
}

static void t_placement_unknown_role(void) {   // §1.2 r5 E_INVALID: an unknown role; §0 unknown selector values
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostThreadPlacement p[2] = { placement(GFXHOST_ROLE_RENDER), placement(GFXHOST_ROLE_ENCODE + 1) };
    e.cfg.threads = p;
    e.cfg.thread_count = 2;
    b2_create_fails(&e, GFXHOST_E_INVALID);
    p[1].role = 0;
    b2_create_fails(&e, GFXHOST_E_INVALID);
    b2_destroy(&e);
}

// Every role, mask, priority and cap is accepted, and freeing the caller's array right after create is safe (an
// ASan run would catch a later read). That the threads use the copy is t_placement_copied.
static void t_placement_all_roles_accepted(void) {   // §1.12: placement validated (any mask, priority, cap)
    B2Env e;
    b2_env_init(&e, B2_SYNC);                              // no library thread, so 0 below (§0 table)
    GfxhostThreadPlacement *p = calloc(6, sizeof *p);
    CHECK(p != NULL);
    for (uint32_t r = 0; r < 6; r++) {
        p[r] = placement(GFXHOST_ROLE_RENDER + r);
        p[r].cpu_mask[0] = 1;
        p[r].priority = (int32_t)r;
        p[r].max_threads = r;
    }
    e.cfg.threads = p;
    e.cfg.thread_count = 6;
    GfxhostInstance *inst = b2_create(&e);
    memset(p, 0xFF, 6 * sizeof *p);                        // copied at create: the caller's array is dead now
    free(p);
    GfxhostCaps caps = { .size = sizeof caps };
    EXPECT_RES(gfxhost_caps(inst, &caps), GFXHOST_OK);
    EXPECT_EQ(gfxhost_threads(inst, NULL, 0), 0);
    b2_destroy(&e);
}

static void t_placement_element_size(void) {   // C1, (placements are a size-prefixed array)
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostThreadPlacement p[2] = { placement(GFXHOST_ROLE_RENDER), placement(GFXHOST_ROLE_IO) };
    p[1].size = (uint32_t)sizeof p[1] - 8;
    e.cfg.threads = p;
    e.cfg.thread_count = 2;
    b2_create_fails(&e, GFXHOST_E_INVALID);
    b2_destroy(&e);
}

static void t_placement_duplicate_roles(void) {   // §1.2 r5 E_INVALID: two placements for one role;
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostThreadPlacement p[3] = { placement(GFXHOST_ROLE_IO), placement(GFXHOST_ROLE_RENDER), placement(GFXHOST_ROLE_IO) };
    p[2].priority = 5;                                     // even with different values
    e.cfg.threads = p;
    e.cfg.thread_count = 3;
    b2_create_fails(&e, GFXHOST_E_INVALID);
    b2_destroy(&e);
}

static void t_placement_copied(void) {   // §1.2 Post: every config array copied (placements applied at thread start)
    int a = 0, b = 0;
    if (!two_allowed_cpus(&a, &b)) TH_SKIP("needs at least two CPUs in this process's affinity");
    B2Env e;
    b2_env_init(&e, 0);
    GfxhostThreadPlacement *p = calloc(6, sizeof *p);
    CHECK(p != NULL);
    for (uint32_t r = 0; r < 6; r++) {
        p[r] = placement(GFXHOST_ROLE_RENDER + r);
        p[r].cpu_mask[a / 64] |= 1ull << (a % 64);
    }
    e.cfg.threads = p;
    e.cfg.thread_count = 6;
    GfxhostInstance *inst = b2_create(&e);
    memset(p, 0xFF, 6 * sizeof *p);
    free(p);
    static List l;
    list_threads(inst, &l);
    char want[16];
    snprintf(want, sizeof want, "%d", a);
    for (uint32_t i = 0; i < l.n; i++) {
        char cpus[64];
        cpus_allowed(l.t[i].os_tid, cpus, sizeof cpus);
        if (strcmp(cpus, want) != 0) th__soft_failures++;
    }
    b2_destroy(&e);
}

static const th_case cases[] = {
    TH_CASE(t_threads_list, "CONTRACTS §1.4, §0 table; (B3)"),
    TH_CASE(t_threads_sync_mode, "CONTRACTS §0 table r5, §1.4; gfxhost_testing.h"),
    TH_CASE(t_threads_failure_sets_error, "CONTRACTS §0 table"),
    TH_CASE(t_placement_cpu_mask_applied, "; F5.15 (B3)"),
    TH_CASE(t_placement_zero_mask_inherits, "header GfxhostThreadPlacement; F5.15 (B3)"),
    TH_CASE(t_placement_priority, "header GfxhostThreadPlacement; F5.15 (B3)"),
    TH_CASE(t_placement_worker_cap, "header GfxhostThreadPlacement; N5.4 (B3)"),
    TH_CASE(t_placement_worker_count_from_mask, "CONTRACTS §1.4 r5 (B3)"),
    TH_CASE(t_placement_limit, "CONTRACTS §6 r6 placements, §0 precedence"),
    TH_CASE(t_placement_unknown_role, "CONTRACTS §1.2 r5, §0 unknown values"),
    TH_CASE(t_placement_all_roles_accepted, "CONTRACTS §1.12 placement data; F5.15"),
    TH_CASE(t_placement_element_size, "CONTRACTS §0 C1; "),
    TH_CASE(t_placement_duplicate_roles, "CONTRACTS §1.2 r5; "),
    TH_CASE(t_placement_copied, "CONTRACTS §1.2 Post; F5.15 (B3)"),
};
TH_MAIN(cases)
