// SPDX-License-Identifier: MIT
// The shader preparation guards (shader_guard.h): the memory gate's arithmetic, the in-flight slots of a run that
// died becoming the skip list, the heavy list, the per-driver / per-library file, and a preparation run that leaves
// skipped records out and builds heavy ones first.
#include "../../src/nvn/shader_prep.c"
#include "../../src/nvn/shader_guard.c"
#include <assert.h>
#include <sys/wait.h>
#include "../../src/nvn/nxglue_debug.h"

// (the backend: records what the preparation built, in order)
static uint64_t built[16];
static int nbuilt;
bool renderer_prepare_begin(void) { return true; }
bool renderer_prepare_ex(const ShaderRec *r, const ShaderBlob *v, const ShaderBlob *f, bool p) {
    (void)v, (void)f, (void)p;
    if (nbuilt < 16) built[nbuilt++] = r->vs;
    return true;
}
int renderer_prepare_pending(void) { return 0; }
void renderer_prepare_end(void) {}
uint64_t renderer_prepare_worker_ns(void) { return 0; }
uint8_t renderer_record_flags(void) { return 2; }
static const char *t_driver = "tag A";
bool renderer_driver_key(char *out, size_t n) { if (!t_driver) return false; snprintf(out, n, "%s", t_driver); return true; }
uint64_t renderer_cache_bytes(void) { return 0; }
void renderer_prepare_save(void) {}
int renderer_prepare_builders(bool on, int want) { (void)on; return want > 0 ? want : 1; }
uint64_t renderer_present_count(void) { return 0; }
bool shader_seen_on(void) { return false; }
void shader_seen_note(const ShaderRec *r) { (void)r; }
bool shader_seen_shipped(const char *l) { (void)l; return false; }
char *shader_seen_read(uint64_t *g) { *g = 0; return NULL; }
void shader_seen_prep_done(uint64_t g, const char *k) { (void)g, (void)k; }
bool shader_code_has(uint64_t h) { (void)h; return true; }  // (every record's code is in the store)
uint8_t *shader_code_get(uint64_t h, ShaderBlob *b) {
    (void)h;
    uint8_t *d = calloc(1, 0x100);
    b->code = d, b->size = 0x100, b->control = NULL, b->const_offset = 0, b->const_size = 0;
    return d;
}
void shader_code_release(void) {}

#define K1 0x1111111111111111ull
#define K2 0x2222222222222222ull
// one step in a fresh process (the guard opens once per process, as in a game run)
static void step(void (*fn)(void)) {
    fflush(stdout);
    pid_t p = fork();
    assert(p >= 0);
    if (!p) { fn(); _exit(0); }
    int st;
    assert(waitpid(p, &st, 0) == p && WIFEXITED(st) && WEXITSTATUS(st) == 0);
}
static void s_die_building(void) {  // a run that dies while building K1 (K2's build finished)
    shader_guard_open("tag A", "lib 1");
    assert(shader_guard_skip_count() == 0 && shader_guard_heavy_count() == 0);
    int a = shader_guard_begin(K1), b = shader_guard_begin(K2);
    assert(a >= 0 && b >= 0 && a != b);
    shader_guard_end(b);
    shader_guard_build_ms(K2, 1500);  // (heavy)
    shader_guard_build_ms(K1 ^ 1, 999);  // (not heavy)
    shader_guard_save();
    _exit(0);  // (no clean exit: K1 stays in flight)
}
static void s_next_run(void) {  // the next run: K1 skipped, K2 heavy
    shader_guard_open("tag A", "lib 1");
    assert(shader_guard_skipped(K1) && !shader_guard_skipped(K2));
    assert(shader_guard_heavy_ms(K2) == 1500 && !shader_guard_heavy_ms(K1 ^ 1) && shader_guard_heavy_count() == 1);
    int a = shader_guard_begin(K2);  // (a clean quit with a build still running: not a crash)
    assert(a >= 0);
    shader_guard_clean_exit();
}
static void s_clean_after(void) {
    shader_guard_open("tag A", "lib 1");
    assert(shader_guard_skip_count() == 1 && !shader_guard_skipped(K2));
}
static void s_new_lib(void) {  // a new library build: the skip list is tried again, the heavy list stays
    shader_guard_open("tag A", "lib 2");
    assert(!shader_guard_skipped(K1) && shader_guard_heavy_ms(K2) == 1500);
}
static void s_new_driver(void) {  // another driver: both lists empty
    shader_guard_open("tag B", "lib 2");
    assert(shader_guard_skip_count() == 0 && shader_guard_heavy_count() == 0);
}
static void s_off(void) {
    nxglue_debug_setenv("NXGLUE_DEBUG_FEATURE:shader_guard", "0");
    shader_guard_open("tag B", "lib 2");
    assert(shader_guard_begin(K1) == -1);
}
static void s_crash_hook(void) {  // NXGLUE_DEBUG_TEST=prep_crash=2: the second build crashes, after its slot is written
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:prep_crash", "2");
    shader_guard_open("tag C", "lib 1");
    int a = shader_guard_begin(K1);
    shader_guard_end(a);
    shader_guard_begin(K2);
    _exit(3);  // (not reached)
}
static void s_after_crash(void) {
    shader_guard_open("tag C", "lib 1");
    assert(shader_guard_skipped(K2) && !shader_guard_skipped(K1));
}
static void s_two_inflight(void) {  // a run dies with two records building at once: both suspects, neither skipped
    shader_guard_open("tag D", "lib 1");
    assert(shader_guard_begin(K1) >= 0 && shader_guard_begin(K2) >= 0 && shader_guard_begin(K2) >= 0);
    _exit(0);
}
static void s_suspects(void) {  // the next run builds them alone; it dies again on K2 alone
    shader_guard_open("tag D", "lib 1");
    assert(!shader_guard_skipped(K1) && !shader_guard_skipped(K2) && shader_guard_suspect(K1) && shader_guard_suspect(K2));
    assert(shader_guard_suspect_count() == 2);
    int a = shader_guard_begin(K1);
    shader_guard_end(a);
    shader_guard_begin(K2);
    _exit(0);
}
static void s_culprit(void) {  // K2 was alone: skipped; K1 still a suspect until a preparation runs through
    shader_guard_open("tag D", "lib 1");
    assert(shader_guard_skipped(K2) && !shader_guard_suspect(K2) && shader_guard_suspect(K1) && !shader_guard_skipped(K1));
    shader_guard_suspects_done();
    assert(shader_guard_suspect_count() == 0);
    shader_guard_clean_exit();
}
static void s_after_culprit(void) {
    shader_guard_open("tag D", "lib 1");
    assert(shader_guard_suspect_count() == 0 && shader_guard_skipped(K2) && shader_guard_skip_count() == 1);
}
// the preparation: records 1-4; record 2 died last time, record 3 was heavy -> 3, 1, 4
static char list_path[256];
static uint64_t vs_of(int i) { return 0xabc0000000000000ull | (uint64_t)i; }
static void s_prep_order(void) {
    char drv[64];
    snprintf(drv, sizeof drv, "tag A");
    FILE *f = fopen(SHADER_GUARD_FILE, "wb");
    assert(f);
    fprintf(f, "%s\ndriver %s\nlib %s\nskip %016" PRIx64 "\nheavy %016" PRIx64 " 2400\n", SHADER_GUARD_MAGIC, drv, gfxhost__build_id(),
            shader_guard_key('G', vs_of(2), 0x77), shader_guard_key('G', vs_of(3), 0x77));
    fclose(f);
    f = fopen(list_path, "wb");
    assert(f);
    fprintf(f, "%s\n", SHADER_VARIANT_MAGIC);
    for (int i = 1; i <= 4; i++) {
        ShaderRec r = {0};
        r.kind = 'G', r.vs = vs_of(i), r.fs = 0x77, r.flags = 2, r.ncolor = 1, r.color[0] = 0x25, r.samples = 1, r.channel_mask = 0xf;
        r.topo = 2, r.poly_fill = 1;
        char line[2048];
        shader_rec_format(&r, line, sizeof line);
        fprintf(f, "%s\n", line);
    }
    fclose(f);
    nxglue_debug_setenv("NXGLUE_DEBUG_TRACE:shader_list", list_path);
    assert(shader_prep_run("/nonexistent-romfs", NULL, NULL));
    assert(nbuilt == 3 && built[0] == vs_of(3) && built[1] == vs_of(1) && built[2] == vs_of(4));
}

int main(void) {
    // the memory gate
    assert(shader_mem_meminfo_mb("MemTotal: 16000000 kB\nMemFree: 100 kB\nMemAvailable:    3145728 kB\n") == 3072);
    assert(shader_mem_meminfo_mb("MemTotal: 1 kB\n") == -1 && shader_mem_meminfo_mb(NULL) == -1);
    ShaderMem m = {-1, -1, -1, -1};
    assert(shader_mem_slots(&m, 8, 1024, 256) == 8);       // (nothing known: the cap)
    m.avail_mb = 12000;
    assert(shader_mem_slots(&m, 8, 1024, 256) == 8);       // (plenty)
    m.avail_mb = 1024 + 3 * 256 + 10;
    assert(shader_mem_slots(&m, 8, 1024, 256) == 3);       // (short: fewer)
    m.avail_mb = 1100;
    assert(shader_mem_slots(&m, 8, 1024, 256) == 1);       // (just over the floor: one)
    m.avail_mb = 900;
    assert(shader_mem_slots(&m, 8, 1024, 256) == 0);       // (under the floor: paused)
    m.avail_mb = 12000, m.maps = 65530 - SHADER_MEM_MAPS_RESERVE - 2 * SHADER_MEM_MAPS_PER_BUILD, m.map_max = 65530;
    assert(shader_mem_slots(&m, 8, 1024, 256) == 2);       // (memory maps running out: fewer)
    m.maps = 65000;
    assert(shader_mem_slots(&m, 8, 1024, 256) == 0);       // (none left past the reserve)
    // the guard's files, in a scratch folder; each run in its own process
    char dir[] = "/tmp/t_shaderguard.XXXXXX";
    assert(mkdtemp(dir) && chdir(dir) == 0);
    snprintf(list_path, sizeof list_path, "%s/list.txt", dir);
    mkdir("cache", 0755);
    assert(shader_guard_key('G', 1, 2) != shader_guard_key('G', 2, 1) && shader_guard_key('C', 5, 1) == shader_guard_key('C', 5, 2));
    step(s_die_building);
    step(s_next_run);
    step(s_clean_after);
    step(s_new_lib);
    step(s_new_driver);
    step(s_off);
    {  // (the crash hook ends its process with SIGSEGV)
        fflush(stdout);
        pid_t p = fork();
        assert(p >= 0);
        if (!p) s_crash_hook();
        int st;
        assert(waitpid(p, &st, 0) == p && WIFSIGNALED(st) && WTERMSIG(st) == SIGSEGV);
    }
    step(s_after_crash);
    step(s_two_inflight);
    step(s_suspects);
    step(s_culprit);
    step(s_after_culprit);
    step(s_prep_order);
    remove(SHADER_GUARD_FILE), remove(SHADER_INFLIGHT_FILE), remove(PREP_STATE_FILE), remove(list_path), rmdir("cache");
    assert(chdir("/") == 0 && rmdir(dir) == 0);
    printf("t_core_shaderguard: ok\n");
    return 0;
}
