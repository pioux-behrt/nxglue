// tests/util/b2.h: shared helpers for the B2 contract tests (tests/b2). Test-only, MIT.
// SPDX-License-Identifier: MIT
//
// Written from include/gfxhost_next.h, include/gfxhost_testing.h and docs/CONTRACTS.md alone. The minimal config
// below is CONTRACTS §1.2 "the minimal config" (r5: size, host_abi, host, cache_root; QUESTIONS.md Q2, closed),
// plus a testing config for the seams; every test builds on it.
#pragma once
#include "th.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <pthread.h>
#include <sys/stat.h>

#ifndef GFXHOST_TESTING
#  define GFXHOST_TESTING 1
#endif
#include "gfxhost_next.h"
#include "gfxhost_vulkan.h"   // CI runs the Vulkan backend on lavapipe: the tests use its handles
#include "gfxhost_testing.h"

// ---- result names, the harness's own (the library's gfxhost_result_name is under test)
static inline const char *b2_code_name(GfxhostResult r) {
    switch (r) {
    case GFXHOST_OK: return "GFXHOST_OK";
    case GFXHOST_PENDING: return "GFXHOST_PENDING";
    case GFXHOST_FROZEN: return "GFXHOST_FROZEN";
    case GFXHOST_E_INVALID: return "GFXHOST_E_INVALID";
    case GFXHOST_E_ABI: return "GFXHOST_E_ABI";
    case GFXHOST_E_UNSUPPORTED: return "GFXHOST_E_UNSUPPORTED";
    case GFXHOST_E_NO_MEMORY: return "GFXHOST_E_NO_MEMORY";
    case GFXHOST_E_DEVICE: return "GFXHOST_E_DEVICE";
    case GFXHOST_E_DEVICE_LOST: return "GFXHOST_E_DEVICE_LOST";
    case GFXHOST_E_CONFLICT: return "GFXHOST_E_CONFLICT";
    case GFXHOST_E_STALE: return "GFXHOST_E_STALE";
    case GFXHOST_E_NOT_FOUND: return "GFXHOST_E_NOT_FOUND";
    case GFXHOST_E_HASH_VERSION: return "GFXHOST_E_HASH_VERSION";
    case GFXHOST_E_MODULE_VERSION: return "GFXHOST_E_MODULE_VERSION";
    case GFXHOST_E_BUSY: return "GFXHOST_E_BUSY";
    case GFXHOST_E_TIMEOUT: return "GFXHOST_E_TIMEOUT";
    case GFXHOST_E_WRONG_LANE: return "GFXHOST_E_WRONG_LANE";
    case GFXHOST_E_HASH_ZERO: return "GFXHOST_E_HASH_ZERO";
    case GFXHOST_E_GLSL_ABI: return "GFXHOST_E_GLSL_ABI";
    case GFXHOST_E_BUDGET: return "GFXHOST_E_BUDGET";
    case GFXHOST_E_NO_PRESENT: return "GFXHOST_E_NO_PRESENT";
    case GFXHOST_E_NOT_RECORDING: return "GFXHOST_E_NOT_RECORDING";
    case GFXHOST_E_LIMIT: return "GFXHOST_E_LIMIT";
    case GFXHOST_E_IO: return "GFXHOST_E_IO";
    default: return "(unknown code)";
    }
}

#define CHECK_RES(expr, want) do { GfxhostResult b2_r_ = (expr), b2_w_ = (want); \
    if (b2_r_ != b2_w_) { th__report(__FILE__, __LINE__, "CHECK_RES failed: %s returned %s (0x%x), want %s", \
                                     #expr, b2_code_name(b2_r_), (unsigned)b2_r_, b2_code_name(b2_w_)); th__die(); } \
    } while (0)
#define EXPECT_RES(expr, want) do { GfxhostResult b2_r_ = (expr), b2_w_ = (want); \
    if (b2_r_ != b2_w_) { th__report(__FILE__, __LINE__, "EXPECT_RES failed: %s returned %s (0x%x), want %s", \
                                     #expr, b2_code_name(b2_r_), (unsigned)b2_r_, b2_code_name(b2_w_)); \
                          th__soft_failures++; } } while (0)
// Success as the contract defines it (CONTRACTS §0: never compare with GFXHOST_OK)
#define CHECK_SUCCEEDED(expr) do { GfxhostResult b2_r_ = (expr); \
    if (!GFXHOST_SUCCEEDED(b2_r_)) { th__report(__FILE__, __LINE__, "CHECK_SUCCEEDED failed: %s returned %s (0x%x)", \
                                              #expr, b2_code_name(b2_r_), (unsigned)b2_r_); th__die(); } } while (0)

// The calling thread's last error length (CONTRACTS §1.1); 0 = no error on this thread.
static inline uint32_t b2_err_len(GfxhostInstance *inst) { return gfxhost_last_error(inst, NULL, 0); }
static inline const char *b2_err_text(GfxhostInstance *inst) {
    static _Thread_local char buf[1024];
    buf[0] = 0;
    gfxhost_last_error(inst, buf, sizeof buf);
    return buf;
}

// ---- host callbacks: counted, so tests can check "logged" (CONTRACTS §0 void calls)
static int b2_verbose;
static unsigned b2_log_count[4];
static unsigned b2_log_total;
static char b2_last_log[512];
static inline void b2_host_log(void *ctx, uint32_t level, const char *msg) {
    (void)ctx;
    if (level < 4) b2_log_count[level]++;
    b2_log_total++;
    snprintf(b2_last_log, sizeof b2_last_log, "%s", msg ? msg : "");
    if (b2_verbose) fprintf(stdout, "    [log %u] %s\n", level, msg ? msg : "");
}
// fatal must not return (GfxhostHost); no B2 test expects it, so it ends the test as a failure.
static inline void b2_host_fatal(void *ctx, const char *msg) {
    (void)ctx;
    fprintf(stdout, "    fatal() called: %s\n", msg ? msg : "(null)");
    fflush(stdout);
    _exit(86);
}
static inline uint64_t b2_host_call_guest(void *ctx, void *guest_ctx, uint64_t addr, const uint64_t *args, uint32_t n) {
    (void)ctx; (void)guest_ctx; (void)addr; (void)args; (void)n;
    return 0;
}

// ---- temp dirs (each test gets its own cache root; nothing goes to the user's cache)
static inline int b2__rm_cb(const char *p, const struct stat *sb, int flag, struct FTW *ftw) {
    (void)sb; (void)flag; (void)ftw;
    return remove(p);
}
static inline void b2_rmrf(const char *dir) { nftw(dir, b2__rm_cb, 16, FTW_DEPTH | FTW_PHYS); }
// under the test's own scratch folder (th_tmpdir: the harness removes it when the test ends, also after a failed
// CHECK); B2_TMP or /tmp outside the harness
static inline void b2_mkdtemp(char *out, size_t n) {
    const char *base = th_tmpdir()[0] ? th_tmpdir() : getenv("B2_TMP");
    snprintf(out, n, "%s/gfxhost-b2-XXXXXX", base && *base ? base : "/tmp");
    CHECKF(mkdtemp(out) != NULL, "mkdtemp(%s): %s", out, strerror(errno));
}
static unsigned b2__count;
static inline int b2__count_cb(const char *p, const struct stat *sb, int flag, struct FTW *ftw) {
    (void)p; (void)sb; (void)flag;
    if (ftw->level > 0) b2__count++;
    return 0;
}
// number of files and directories below dir (dir itself not counted)
static inline unsigned b2_tree_count(const char *dir) {
    b2__count = 0;
    nftw(dir, b2__count_cb, 16, FTW_PHYS);
    return b2__count;
}
static const char *b2__needle;
static int b2__found;
static inline int b2__find_cb(const char *p, const struct stat *sb, int flag, struct FTW *ftw) {
    (void)sb; (void)flag;
    if (strstr(p + ftw->base, b2__needle)) b2__found++;
    return 0;
}
// number of entries below dir whose own name contains needle
static inline int b2_tree_find(const char *dir, const char *needle) {
    b2__needle = needle;
    b2__found = 0;
    nftw(dir, b2__find_cb, 16, FTW_PHYS);
    return b2__found;
}
static inline int b2__find_prefix_cb(const char *p, const struct stat *sb, int flag, struct FTW *ftw) {
    (void)sb; (void)flag;
    if (strncmp(p + ftw->base, b2__needle, strlen(b2__needle)) == 0) b2__found++;
    return 0;
}
// number of entries below dir whose own name starts with prefix
static inline int b2_tree_find_prefix(const char *dir, const char *prefix) {
    b2__needle = prefix;
    b2__found = 0;
    nftw(dir, b2__find_prefix_cb, 16, FTW_PHYS);
    return b2__found;
}
static inline void b2_write_file(const char *path, const char *text) {
    char tmp[4096];
    snprintf(tmp, sizeof tmp, "%s", path);
    for (char *s = tmp + 1; *s; s++)
        if (*s == '/') { *s = 0; mkdir(tmp, 0700); *s = '/'; }
    FILE *f = fopen(path, "w");
    CHECKF(f != NULL, "fopen(%s): %s", path, strerror(errno));
    fputs(text, f);
    fclose(f);
}
static inline int b2_exists(const char *path) { struct stat st; return stat(path, &st) == 0; }

// threads of this process (/proc/self/task)
static inline unsigned b2_thread_count(void) {
    DIR *d = opendir("/proc/self/task");
    unsigned n = 0;
    if (!d) return 0;
    for (struct dirent *e; (e = readdir(d)) != NULL;)
        if (e->d_name[0] != '.') n++;
    closedir(d);
    return n;
}

// the thread count once it is back to want, or after 2 s: a driver thread that has been joined can stay listed in
// /proc/self/task for a moment (seen with lavapipe under ASan), while a thread left running stays
static inline unsigned b2_thread_count_settled(unsigned want) {
    unsigned n = b2_thread_count();
    for (int i = 0; i < 200 && n > want; i++) {
        struct timespec ts = { 0, 10 * 1000 * 1000 };
        nanosleep(&ts, NULL);
        n = b2_thread_count();
    }
    return n;
}

// ---- milestones: a test whose behaviour CONTRACTS §1.12 puts in B3 is kept, and skipped with a "B3" reason; one
// that needs the stage-A NVN core in the library (M1b: it still links LASRecomp) with an "M1b" reason. Every skip
// must be listed in tests/b2/expected-skips.txt with its tag (run.sh fails on any other).
#define B3_TEST(...) TH_SKIP("B3: " __VA_ARGS__)
#define M1B_TEST(...) TH_SKIP("M1b: " __VA_ARGS__)

// ---- what the library still holds (F5.8, C5: "nothing is left allocated", "no device left")
// Vulkan objects: this executable's vkCreateInstance / vkDestroyInstance / vkCreateDevice / vkDestroyDevice replace
// the loader's for the statically linked library (b2.mk links the archive into the test) and count the live ones;
// each forwards to the loader (RTLD_NEXT). Host memory and event queues: gfxhost_test_live (testing builds; weak, so a
// test linked against a release library or the stub still links and checks only the Vulkan counts).
#include <dlfcn.h>
#include <stdatomic.h>
static atomic_int b2_vk_instances, b2_vk_devices;
// fault switches for the interposed calls (a test sets them before create): no physical device at all, or
// vkCreateDevice failing with b2_vk_create_device_error, so create fails after the VkInstance exists
static int b2_vk_hide_devices;
static VkResult b2_vk_create_device_error;
static void *b2__next(const char *name) {
    void *f = dlsym(RTLD_NEXT, name);
    CHECKF(f != NULL, "dlsym(RTLD_NEXT, %s): %s", name, dlerror());
    return f;
}
VKAPI_ATTR VkResult VKAPI_CALL vkCreateInstance(const VkInstanceCreateInfo *ci, const VkAllocationCallbacks *a,
                                                VkInstance *out) {
    PFN_vkCreateInstance f;
    void *p = b2__next("vkCreateInstance");
    memcpy(&f, &p, sizeof f);
    VkResult r = f(ci, a, out);
    if (r == VK_SUCCESS) atomic_fetch_add(&b2_vk_instances, 1);
    return r;
}
VKAPI_ATTR void VKAPI_CALL vkDestroyInstance(VkInstance inst, const VkAllocationCallbacks *a) {
    PFN_vkDestroyInstance f;
    void *p = b2__next("vkDestroyInstance");
    memcpy(&f, &p, sizeof f);
    if (inst) atomic_fetch_sub(&b2_vk_instances, 1);
    f(inst, a);
}
VKAPI_ATTR VkResult VKAPI_CALL vkEnumeratePhysicalDevices(VkInstance inst, uint32_t *n, VkPhysicalDevice *out) {
    if (b2_vk_hide_devices) {
        *n = 0;
        return VK_SUCCESS;
    }
    PFN_vkEnumeratePhysicalDevices f;
    void *p = b2__next("vkEnumeratePhysicalDevices");
    memcpy(&f, &p, sizeof f);
    return f(inst, n, out);
}
VKAPI_ATTR VkResult VKAPI_CALL vkCreateDevice(VkPhysicalDevice pd, const VkDeviceCreateInfo *ci,
                                              const VkAllocationCallbacks *a, VkDevice *out) {
    if (b2_vk_create_device_error != VK_SUCCESS) return b2_vk_create_device_error;
    PFN_vkCreateDevice f;
    void *p = b2__next("vkCreateDevice");
    memcpy(&f, &p, sizeof f);
    VkResult r = f(pd, ci, a, out);
    if (r == VK_SUCCESS) atomic_fetch_add(&b2_vk_devices, 1);
    return r;
}
VKAPI_ATTR void VKAPI_CALL vkDestroyDevice(VkDevice dev, const VkAllocationCallbacks *a) {
    PFN_vkDestroyDevice f;
    void *p = b2__next("vkDestroyDevice");
    memcpy(&f, &p, sizeof f);
    if (dev) atomic_fetch_sub(&b2_vk_devices, 1);
    f(dev, a);
}
#pragma weak gfxhost_test_live

typedef struct B2Live {
    int vk_instances, vk_devices;
    int have_lib;                         // gfxhost_test_live answered (a testing build of the library)
    GfxhostTestLive lib;
} B2Live;
static inline B2Live b2_live(void) {
    B2Live l;
    memset(&l, 0, sizeof l);
    l.vk_instances = atomic_load(&b2_vk_instances);
    l.vk_devices = atomic_load(&b2_vk_devices);
    if (gfxhost_test_live) {
        l.lib.size = (uint32_t)sizeof l.lib;
        l.have_lib = gfxhost_test_live(&l.lib) == GFXHOST_OK;
    }
    return l;
}
// CHECK that nothing the library made is alive (no instance, no VkInstance / VkDevice, no queue, no host memory);
// where names the moment for the message. Called after every failed create in the fault loops, and at the end of
// every test (b2__end_check).
// (A testing library's C0 bridge keeps the NVN core and the one VkInstance and VkDevice it was attached to:
// bridge_vk,. M1b removes it.)
#define B2_CHECK_NOTHING_LIVE(where) do { B2Live b2_l_ = b2_live(); \
    int b2_held_ = b2_l_.have_lib ? (int)b2_l_.lib.bridge_vk : 0; \
    CHECKF(b2_l_.vk_instances == b2_held_ && b2_l_.vk_devices == b2_held_ && \
           (!b2_l_.have_lib || (b2_l_.lib.instances == 0 && b2_l_.lib.event_queues == 0 && b2_l_.lib.host_allocs == 0)), \
           "%s: still alive: %d VkInstance, %d VkDevice; library: %u instance, %llu event queue, %llu host allocation " \
           "(F5.8: nothing is left allocated, no device left)", (where), b2_l_.vk_instances, b2_l_.vk_devices, \
           b2_l_.lib.instances, (unsigned long long)b2_l_.lib.event_queues, (unsigned long long)b2_l_.lib.host_allocs); \
    } while (0)
// the library's live host allocations (CHECK: a testing build), to compare before and after a failed call (C5)
static inline uint64_t b2_live_allocs(void) {
    B2Live l = b2_live();
    CHECKF(l.have_lib, "gfxhost_test_live doesn't answer: not a testing build of the library");
    return l.lib.host_allocs;
}
// Every test ends with nothing alive: it destroys what it created, and a failed create or a destroy leaves nothing
// behind. A test that can't (none today) sets b2_no_end_check.
static int b2_no_end_check;
static void b2__end_check(void) {
    if (!b2_no_end_check) B2_CHECK_NOTHING_LIVE("at the end of the test");
}
__attribute__((constructor)) static void b2__install_end_check(void) { th_end_hook = b2__end_check; }

// Leaves a last error on this thread (C1: a NULL instance), so a following success can be seen to clear it
// (CONTRACTS §0 r5: every call that can fail clears it on success).
static inline void b2_leave_error(void) {
    GfxhostCaps caps;
    memset(&caps, 0, sizeof caps);
    caps.size = (uint32_t)sizeof caps;
    CHECK_RES(gfxhost_caps(NULL, &caps), GFXHOST_E_INVALID);
    CHECK(gfxhost_last_error(NULL, NULL, 0) > 0);
}

// ---- the minimal config (CONTRACTS §1.2, §1.12: no regions, plugins, settings, placements or surface)
#define B2_SYNC     (1u << 0)    // GFXHOST_CFG_SYNC_WORKERS + GFXHOST_TEST_MANUAL_RENDER: no library thread (§4)
#define B2_NO_TEST  (1u << 1)    // cfg.testing = NULL
#define B2_KEEP_DIR (1u << 2)    // b2_destroy leaves the cache root

typedef struct B2Env {
    GfxhostHost host;
    GfxhostConfig cfg;
    GfxhostTestConfig test;
    char root[256];
    unsigned opts;
    GfxhostInstance *inst;
    GfxhostFault fault;      // b2_fail_alloc's fault table (one entry)
} B2Env;

static inline void b2_env_init(B2Env *e, unsigned opts) {
    memset(e, 0, sizeof *e);
    e->opts = opts;
    b2_verbose = getenv("B2_VERBOSE") != NULL;
    e->host.size = (uint32_t)sizeof e->host;
    e->host.call_guest = b2_host_call_guest;
    e->host.log = b2_host_log;
    e->host.fatal = b2_host_fatal;
    e->test.size = (uint32_t)sizeof e->test;
    if (opts & B2_SYNC) e->test.flags = GFXHOST_TEST_MANUAL_RENDER;
    b2_mkdtemp(e->root, sizeof e->root);
    e->cfg.size = (uint32_t)sizeof e->cfg;
    e->cfg.host_abi = NXGLUE_ABI;
    e->cfg.host = &e->host;
    e->cfg.cache_root = e->root;
    e->cfg.flags = (opts & B2_SYNC) ? GFXHOST_CFG_SYNC_WORKERS : 0u;
    e->cfg.testing = (opts & B2_NO_TEST) ? NULL : &e->test;
}

// create and require success (most B2 calls need a live instance, CONTRACTS §2.1 LIVE)
static inline GfxhostInstance *b2_create(B2Env *e) {
    GfxhostInstance *inst = NULL;
    GfxhostResult r = gfxhost_create(&e->cfg, &inst);
    CHECKF(GFXHOST_SUCCEEDED(r) && inst != NULL, "gfxhost_create returned %s (0x%x), inst %p: %s", b2_code_name(r),
           (unsigned)r, (void *)inst, b2_err_text(NULL));
    e->inst = inst;
    return inst;
}

static inline void b2_destroy(B2Env *e) {
    if (e->inst) {
        GfxhostResult r = gfxhost_destroy(e->inst, 0, 0);
        e->inst = NULL;
        EXPECT(GFXHOST_SUCCEEDED(r));
    }
    if (!(e->opts & B2_KEEP_DIR) && e->root[0]) b2_rmrf(e->root);
}

// expect create to fail with want; checks the §1.2 error postconditions that are cheap to observe
static inline void b2_create_fails(B2Env *e, GfxhostResult want) {
    GfxhostInstance *inst = (GfxhostInstance *)(uintptr_t)0x1;   // *out is ignored on input (§1.2 Pre)
    GfxhostResult r = gfxhost_create(&e->cfg, &inst);
    CHECKF(r == want, "gfxhost_create returned %s (0x%x), want %s", b2_code_name(r), (unsigned)r, b2_code_name(want));
    CHECKF(inst == NULL, "gfxhost_create failed but *out = %p (must be NULL, §1.2 Post)", (void *)inst);
    CHECKF(b2_err_len(NULL) > 0, "gfxhost_last_error(NULL) is empty after a failed create (§1.2 Post)");
    // §0 r5: the text is "<call>: <GFXHOST_E_ name>: <detail>"; a test may match the call and the code name
    char head[96];
    snprintf(head, sizeof head, "gfxhost_create: %s", b2_code_name(want));
    CHECKF(strncmp(b2_err_text(NULL), head, strlen(head)) == 0, "last_error \"%s\" doesn't start with \"%s\" (§0)",
           b2_err_text(NULL), head);
}

// ---- GFXHOST_FAULT_ALLOC (CONTRACTS §4): fail one host allocation, the n-th from create on (0 = the first)
static inline void b2_fail_alloc(B2Env *e, uint32_t n) {
    memset(&e->fault, 0, sizeof e->fault);
    e->fault.size = (uint32_t)sizeof e->fault;
    e->fault.point = GFXHOST_FAULT_ALLOC;
    e->fault.after_n = n;
    e->fault.count = 1;
    e->test.faults = &e->fault;
    e->test.fault_count = 1;
}
// How many host allocations a create of e's config makes: gfxhost_test_fault_counts after a create whose fault never
// fires. The instance is destroyed again (the cache root stays); e's fault table is left empty.
static inline uint64_t b2_create_allocs(B2Env *e) {
    b2_fail_alloc(e, UINT32_MAX);
    GfxhostInstance *inst = b2_create(e);
    uint64_t reached = 0, fired = 0;
    CHECK_RES(gfxhost_test_fault_counts(inst, GFXHOST_FAULT_ALLOC, &reached, &fired), GFXHOST_OK);
    CHECK_EQ(fired, 0);
    CHECK_RES(gfxhost_destroy(inst, 0, 0), GFXHOST_OK);
    e->inst = NULL;
    e->test.faults = NULL;
    e->test.fault_count = 0;
    return reached;
}

// ---- guest regions: a PROT_NONE reservation aligned to 2 MB (GfxhostGuestRegion.host_base)
#include <sys/mman.h>
static inline void *b2_reserve(uint64_t len) {
    const uint64_t two_mb = 2ull << 20;
    uint8_t *p = mmap(NULL, (size_t)(len + two_mb), PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    CHECKF(p != MAP_FAILED, "mmap: %s", strerror(errno));
    uintptr_t a = ((uintptr_t)p + (uintptr_t)two_mb - 1) & ~(uintptr_t)(two_mb - 1);
    return (void *)a;
}
static inline void b2_region(GfxhostGuestRegion *r, uint32_t id, uint64_t guest_base, uint64_t len) {
    memset(r, 0, sizeof *r);
    r->size = (uint32_t)sizeof *r;
    r->id = id;
    r->kind = GFXHOST_MEM_HEAP;
    r->guest_base = guest_base;
    r->reserved_len = len;
    r->host_base = b2_reserve(len);
    r->page = 4096;
}

// ---- plugins and rules
static inline void b2_plugin(GfxhostPlugin *p, const char *name) {
    memset(p, 0, sizeof *p);
    p->size = (uint32_t)sizeof *p;
    p->abi = GFXHOST_PLUGIN_ABI;
    p->name = name;
    p->hash_version = GFXHOST_HASH_V1;
}
static inline void b2_rule(GfxhostShaderRule *r, uint32_t stage, uint64_t hash, uint32_t quirks) {
    memset(r, 0, sizeof *r);
    r->size = (uint32_t)sizeof *r;
    r->stage = stage;
    r->hash = hash;
    r->quirks = quirks;
    r->enabled = 1;
}
// a synthetic non-zero hash per index (no game data)
static inline uint64_t b2_hash(uint32_t i) { return 0x5eed000000000000ull | ((uint64_t)i + 1); }

// ---- the CONTRACTS §5.2 generator specs (fill:, seq:, ascii:, words:, hashes:); interpretation: QUESTIONS.md Q9
static inline size_t b2_gen(const char *spec, uint8_t *out, size_t n) {
    if (strncmp(spec, "fill:", 5) == 0) {
        unsigned v = (unsigned)strtoul(spec + 5, NULL, 16);
        memset(out, (int)v, n);
        return n;
    }
    if (strncmp(spec, "seq:", 4) == 0) {
        char *end;
        unsigned long m = strtoul(spec + 4, &end, 10);
        unsigned long a = strtoul(end + 1, NULL, 10);
        for (size_t i = 0; i < n; i++) out[i] = (uint8_t)((i * m + a) & 0xffu);
        return n;
    }
    if (strncmp(spec, "ascii:", 6) == 0) {
        size_t l = strlen(spec + 6);
        for (size_t i = 0; i < n; i++) out[i] = (uint8_t)spec[6 + (i % l)];
        return n;
    }
    if (strncmp(spec, "words:", 6) == 0) {
        uint32_t w[64];
        size_t nw = 0;
        const char *s = spec + 6;
        while (*s && nw < 64) {
            char *end;
            w[nw++] = (uint32_t)strtoul(s, &end, 16);
            s = *end == ',' ? end + 1 : end;
        }
        for (size_t i = 0; i < n; i++) out[i] = (uint8_t)(w[(i / 4) % nw] >> (8 * (i % 4)));
        return n;
    }
    return 0;
}

// ---- tests/data/hash_vectors.tsv
typedef struct B2Vec {
    char kind[16], id[64], spec[256];
    uint64_t n[11];      // numeric columns in file order
    unsigned nn;
    char value[64];
} B2Vec;
static inline unsigned b2_load_vectors(B2Vec *out, unsigned max) {
    const char *dir = getenv("B2_DATA");
    char path[512];
    snprintf(path, sizeof path, "%s/hash_vectors.tsv", dir && *dir ? dir : "tests/data");
    FILE *f = fopen(path, "r");
    CHECKF(f != NULL, "open %s: %s (set B2_DATA)", path, strerror(errno));
    char line[1024];
    unsigned n = 0;
    while (fgets(line, sizeof line, f) && n < max) {
        if (line[0] == '#' || line[0] == '\n') continue;
        line[strcspn(line, "\r\n")] = 0;
        char *cols[16];
        unsigned nc = 0;
        for (char *tok = strtok(line, "\t"); tok && nc < 16; tok = strtok(NULL, "\t")) cols[nc++] = tok;
        if (nc < 4) continue;
        B2Vec *v = &out[n];
        memset(v, 0, sizeof *v);
        snprintf(v->kind, sizeof v->kind, "%s", cols[0]);
        snprintf(v->id, sizeof v->id, "%s", cols[1]);
        snprintf(v->spec, sizeof v->spec, "%s", cols[2]);
        for (unsigned i = 3; i + 1 < nc && v->nn < 11; i++) v->n[v->nn++] = strtoull(cols[i], NULL, 0);
        snprintf(v->value, sizeof v->value, "%s", cols[nc - 1]);
        n++;
    }
    fclose(f);
    return n;
}
