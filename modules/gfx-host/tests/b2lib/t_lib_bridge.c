// White-box tests of the C0 core bridge (src/api/bridge.c, src/bridge/): the
// stage-A core as a process singleton in the testing library. Each test is its own process (th.h forks), so each
// starts with no core attached.
// SPDX-License-Identifier: MIT
#include "b2.h"
#include "api.h"

#include "nvnscript.h"

#include <dirent.h>
#include <stdatomic.h>
#include <sys/syscall.h>
#include <fcntl.h>
#include <unistd.h>

static int task_count(void) {   // this process's threads
    DIR *d = opendir("/proc/self/task");
    if (!d) return -1;
    int n = 0;
    for (struct dirent *de; (de = readdir(d));) n += de->d_name[0] != '.';
    closedir(d);
    return n;
}


// The driver (Mesa util_queue: the shader disk cache's "disk$N" workers) starts worker threads lazily, when a job
// queues, which depends on timing, so a thread count taken at one moment is not stable. These helpers compare thread
// ids instead: a task that was not there before must settle (within 2 s) to a name the driver gave it; one that keeps
// the process's own name is a thread of ours (the core's recorder starts unnamed), and was not joined.
#define TASKS_MAX 256
static int task_ids(long *ids, int max) {
    DIR *d = opendir("/proc/self/task");
    if (!d) return -1;
    int n = 0;
    for (struct dirent *de; (de = readdir(d));)
        if (de->d_name[0] != '.' && n < max) ids[n++] = atol(de->d_name);
    closedir(d);
    return n;
}
static int task_has(const long *ids, int n, long id) {
    for (int i = 0; i < n; i++) if (ids[i] == id) return 1;
    return 0;
}
static int task_comm(long id, char *out, size_t sz) {
    char p[64];
    snprintf(p, sizeof p, "/proc/self/task/%ld/comm", id);
    FILE *f = fopen(p, "r");
    out[0] = 0;
    if (!f) return -1;   // (gone meanwhile)
    if (!fgets(out, (int)sz, f)) out[0] = 0;
    fclose(f);
    out[strcspn(out, "\n")] = 0;
    return 0;
}
// The number of tasks that are not in `before` and still carry `own` (the process's name) as their name after up to 2 s
static int unjoined_tasks(const long *before, int nb, const char *own) {
    int bad = 0;
    for (int tries = 0; tries < 200; tries++) {
        long now[TASKS_MAX];
        int n = task_ids(now, TASKS_MAX);
        bad = 0;
        for (int i = 0; i < n; i++) {
            char nm[64];
            if (task_has(before, nb, now[i]) || task_comm(now[i], nm, sizeof nm) != 0) continue;
            if (strcmp(nm, own) == 0) bad++;   // (a driver worker names itself as it starts; if it does not within 2 s, it is ours)
        }
        if (!bad) return 0;
        struct timespec ts = { 0, 10 * 1000 * 1000 };
        nanosleep(&ts, NULL);
    }
    return bad;
}

static GfxhostTestLive live(void) {
    GfxhostTestLive l;
    memset(&l, 0, sizeof l);
    l.size = (uint32_t)sizeof l;
    CHECK_RES(gfxhost_test_live(&l), GFXHOST_OK);
    return l;
}

static void t_lib_bridge_table_without_attach(void) {   // count and names come from the table: nothing attached
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    uint32_t n = gfxhost_proc_count(inst);
    CHECK(n > 100);
    for (uint32_t i = 1; i < n; i++) EXPECT(strcmp(gfxhost_proc_name(inst, i - 1), gfxhost_proc_name(inst, i)) < 0);
    EXPECT(!inst->core_attached);
    EXPECT(inst->vk.swapchain);   // (D17: VK_KHR_swapchain on a headless device too; lavapipe has it)
    EXPECT(gfxhost_proc(inst, "nvnB2NoSuchEntryPoint") == NULL);   // a miss attaches nothing either
    EXPECT(!inst->core_attached);
    b2_destroy(&e);
    EXPECT_EQ(live().bridge_vk, 0);   // the device was destroyed as usual
}

static void t_lib_bridge_attach_keeps_device(void) {   // the first found entry point attaches; destroy hands over
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    unsigned debug = b2_log_count[GFXHOST_LOG_DEBUG];
    CHECK(gfxhost_proc(inst, "nvnDeviceInitialize") != NULL);
    EXPECT(inst->core_attached);
    EXPECT(b2_log_count[GFXHOST_LOG_DEBUG] > debug);   // the attach line and the core's own lines, at DEBUG (D12)
    EXPECT(gfxhost_proc(inst, "nvnQueueFinish") != NULL);   // (attached once: the second lookup just answers)
    EXPECT_EQ(live().bridge_vk, 0);
    b2_destroy(&e);
    GfxhostTestLive l = live();
    EXPECT_EQ(l.bridge_vk, 1);
    EXPECT_EQ(l.instances, 0);
    EXPECT_EQ(l.host_allocs, 0);   // the bridge's copies are the core's, not the instance's
    EXPECT_EQ(atomic_load(&b2_vk_devices), 1);   // (the end check allows exactly bridge_vk of each)
    EXPECT_EQ(atomic_load(&b2_vk_instances), 1);
}

static void t_lib_bridge_one_per_process(void) {   // Q3: another instance gets no entry point
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostInstance *inst = b2_create(&e);
    CHECK(gfxhost_proc(inst, "nvnDeviceInitialize") != NULL);
    b2_destroy(&e);
    b2_env_init(&e, B2_SYNC);
    inst = b2_create(&e);
    EXPECT(gfxhost_proc(inst, "nvnDeviceInitialize") == NULL);
    EXPECT(strstr(b2_err_text(inst), "GFXHOST_E_UNSUPPORTED") != NULL);
    EXPECT(gfxhost_proc_count(inst) > 0);   // (the table still answers)
    EXPECT(!inst->core_attached);
    b2_destroy(&e);   // this one's device is destroyed as usual: only the first stays with the core
}

static void t_lib_bridge_knob_names(void) {   // the core reads the snapshot by GFXHOST_<x> (r15)
    B2Env e;
    b2_env_init(&e, B2_SYNC);
    GfxhostSetting s[] = { { .size = sizeof(GfxhostSetting), .origin = GFXHOST_SETTING_ORIGIN_USER,
                             .key = "NXGLUE_DEBUG_FEATURE:gpu_timer", .value = "0" } };
    e.cfg.settings = s;
    e.cfg.setting_count = 1;
    GfxhostInstance *inst = b2_create(&e);
    // the core's own lines still go to stderr (stage A's LOG, src/nvn/host.h, D12): read them from a file
    char path[300];
    snprintf(path, sizeof path, "%s/stderr.txt", th_tmpdir());
    fflush(stderr);
    int saved = dup(2), fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, 0600);
    CHECK(saved >= 0 && fd >= 0);
    dup2(fd, 2);
    GfxhostProc p = gfxhost_proc(inst, "nvnDeviceInitialize");
    fflush(stderr);
    dup2(saved, 2);
    close(fd), close(saved);
    CHECK(p != NULL);
    char text[16384] = "";
    FILE *f = fopen(path, "r");
    CHECK(f != NULL);
    size_t n = fread(text, 1, sizeof text - 1, f);
    fclose(f);
    text[n] = 0;
    // vk_exec_init says whether its GPU timer is on: NXGLUE_DEBUG_FEATURE=gpu_timer=0 turns it off on any device
    EXPECT(strstr(text, "[vk] GPU timer off") != NULL);
    b2_destroy(&e);
}

// C2 (D15): the core's threads (here the render thread and the recorder, the core's defaults) are joinable, and the
// attached instance's destroy stops and joins them (its exit handlers run there, not at the process's exit)
static void destroy_joins_core(const char *mem_trace) {   // (mem_trace: NULL = the default configuration)
    CHECK(access("/proc/self/task", R_OK) == 0);
    B2Env e;
    b2_env_init(&e, B2_SYNC);   // (no library thread: what remains is the core's)
    static GfxhostGuestRegion heap;
    nvs_heap_region(&heap, 1, 16ull << 20);
    e.cfg.regions = &heap;
    e.cfg.region_count = 1;
    GfxhostSetting ms[] = { { .size = sizeof(GfxhostSetting), .origin = GFXHOST_SETTING_ORIGIN_USER,
                              .key = "NXGLUE_DEBUG_LOG:mem_trace", .value = mem_trace ? mem_trace : "" } };
    if (mem_trace) { e.cfg.settings = ms; e.cfg.setting_count = 1; }   // =1: the memory tracer thread runs and destroy joins it too
    GfxhostInstance *inst = b2_create(&e);
    long before_ids[TASKS_MAX];
    int before_n = task_ids(before_ids, TASKS_MAX);   // (with the device: the driver's own threads, which stay with the held device)
    char own[64];
    CHECK(task_comm((long)syscall(SYS_gettid), own, sizeof own) == 0);
    int before = task_count();
    CHECK(gfxhost_proc(inst, "nvnDeviceInitialize") != NULL);
    NvsScript *sc = nvs_open(inst, 1);
    static const char text[] =
        "$devb = obj NVNdeviceBuilder\ncall nvnDeviceBuilderSetDefaults $devb\ncall nvnDeviceBuilderSetFlags $devb 0\n"
        "$dev = obj NVNdevice\nexpect call nvnDeviceInitialize $dev $devb == 1\n"
        "$qb = obj NVNqueueBuilder\ncall nvnQueueBuilderSetDevice $qb $dev\ncall nvnQueueBuilderSetDefaults $qb\n"
        "$q = obj NVNqueue\nexpect call nvnQueueInitialize $q $qb == 1\ncall nvnQueueFinish $q\n";
    CHECK_RES(nvs_run(sc, text, sizeof text - 1), GFXHOST_OK);
    nvs_close(sc);
    EXPECT(task_count() > before);   // the core's own threads run (the recorder; the render thread at the finish)
    b2_destroy(&e);
    EXPECT_EQ(unjoined_tasks(before_ids, before_n, own), 0);   // every one joined by the destroy (the driver's lazy workers aside)
    EXPECT_EQ(live().bridge_vk, 1);   // the device still stays with the core (D12)
}

static void t_lib_bridge_destroy_joins_core(void) { destroy_joins_core(NULL); }
static void t_lib_bridge_destroy_joins_memtrace(void) { destroy_joins_core("1"); }

// C2b (D19): without MANUAL_RENDER the core's frame loop runs on the library's RENDER thread, the one gfxhost_threads
// lists with its placement: present_record is called there, and destroy returns it and joins it
static _Atomic uint64_t g_pr_tid;
static void pr_tid(void *ctx, const GfxhostPresentTarget *t) {
    (void)ctx, (void)t;
    uint64_t z = 0;
    atomic_compare_exchange_strong(&g_pr_tid, &z, (uint64_t)syscall(SYS_gettid));
}
static void t_lib_bridge_render_thread_is_library_role(void) {
    CHECK(access("/proc/self/task", R_OK) == 0);
    B2Env e;
    static GfxhostGuestRegion heap;
    nvs_frames_init(&e, &heap);
    e.test.flags &= ~GFXHOST_TEST_MANUAL_RENDER;   // (SYNC_WORKERS: no pool, so the RENDER and VSYNC threads, D24)
    e.host.present_record = pr_tid;
    atomic_store(&g_pr_tid, 0);
    GfxhostInstance *inst = b2_create(&e);
    GfxhostThreadInfo ti[8];
    memset(ti, 0, sizeof ti);
    CHECK_EQ(gfxhost_threads(inst, ti, 8), 2);
    EXPECT_EQ(ti[0].role, GFXHOST_ROLE_RENDER);   // (the planned order: RENDER, then VSYNC)
    EXPECT_STR(ti[0].name, "nvnh-translate");
    EXPECT_EQ(ti[1].role, GFXHOST_ROLE_VSYNC);
    char task[64];
    snprintf(task, sizeof task, "/proc/self/task/%llu", (unsigned long long)ti[0].os_tid);
    CHECK(access(task, F_OK) == 0);
    b2_destroy(&e);   // (an instance that never attached the core: its idle RENDER thread is joined)
    EXPECT(access(task, F_OK) != 0);
    nvs_frames_init(&e, &heap);
    e.test.flags &= ~GFXHOST_TEST_MANUAL_RENDER;
    e.host.present_record = pr_tid;
    NvsScript *s = nvs_frames_start(&e);
    memset(ti, 0, sizeof ti);
    CHECK_EQ(gfxhost_threads(e.inst, ti, 8), 2);
    nvs_present(s, 1);
    for (int i = 0; i < 1000 && !atomic_load(&g_pr_tid); i++) {
        struct timespec ts = { 0, 10 * 1000 * 1000 };
        nanosleep(&ts, NULL);
    }
    CHECKF(atomic_load(&g_pr_tid) != 0, "present_record never ran within 10 s (the RENDER thread runs no frames?)");
    EXPECT_EQ(atomic_load(&g_pr_tid), ti[0].os_tid);   // the library's RENDER thread ran the frame
    nvs_close(s);
    snprintf(task, sizeof task, "/proc/self/task/%llu", (unsigned long long)ti[0].os_tid);
    b2_destroy(&e);   // (the core's loop returned, then the thread joined)
    EXPECT(access(task, F_OK) != 0);
}

static const th_case cases[] = {
    TH_CASE(t_lib_bridge_table_without_attach, ", D12"),
    TH_CASE(t_lib_bridge_attach_keeps_device, ", D12"),
    TH_CASE(t_lib_bridge_one_per_process, ", Q3"),
    TH_CASE(t_lib_bridge_knob_names, ", D12"),
    TH_CASE(t_lib_bridge_render_thread_is_library_role, "; CONTRACTS §1.4 gfxhost_threads"),
    TH_CASE(t_lib_bridge_destroy_joins_memtrace, " step 3; the tracer thread (NXGLUE_DEBUG_LOG=mem_trace=1) is joined"),
    TH_CASE(t_lib_bridge_destroy_joins_core, " step 3; CONTRACTS §1.2 destroy Post"),
};
TH_MAIN(cases)
