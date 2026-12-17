// tests/unit/t_setup.c: the setup engine (include/syshost_setup.h) headless, with a fake builder (a shell script that
// speaks the fd-3 protocol), synthetic dumps (headers made here: no game files) and fake device facts.
// SPDX-License-Identifier: MIT
#include "../th.h"
#include "syshost_setup.h"
#include "syshost_setdesc.h"
#include "setup_int.h"
#include "../../src/front/nxglue_debug.h"

#include <sys/file.h>
#include <sys/stat.h>

// ---- synthetic dumps
static void put(const char *path, const void *data, size_t n) {
    FILE *f = fopen(path, "wb");
    CHECKF(f != NULL, "fopen %s", path);
    if (n) CHECK(fwrite(data, 1, n, f) == n);
    fclose(f);
}
static void putf(const char *dir, const char *rel, const char *text) {
    char p[1024];
    snprintf(p, sizeof p, "%s/%s", dir, rel);
    put(p, text, strlen(text));
}
static void mkp(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void mkp(const char *fmt, ...) {
    char p[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(p, sizeof p, fmt, ap);
    va_end(ap);
    su_mkdirs(p);
}
static const uint8_t BID_A[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
static const uint8_t BID_B[8] = {0xa1, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8};
static const uint8_t BID_OLD[8] = {1, 2, 3, 4, 5, 6, 7, 8};
#define TITLE 0x0100000000ABC000ull
// a dump: exefs/main (NSO0 + build id), main.npdm (ACI0 title), romfs/StageData/x (romfs_bytes)
static void dump(const char *d, const uint8_t bid[8], uint64_t title, size_t romfs_bytes) {
    char p[1024];
    mkp("%s/exefs", d);
    uint8_t h[0x100] = {'N', 'S', 'O', '0'};
    memcpy(h + 0x40, bid, 8);
    snprintf(p, sizeof p, "%s/exefs/main", d);
    put(p, h, sizeof h);
    uint8_t m[0x100] = {'M', 'E', 'T', 'A'};
    m[0x70] = 0x80;
    memcpy(m + 0x80, "ACI0", 4);
    for (int i = 0; i < 8; i++) m[0x90 + i] = (uint8_t)(title >> (8 * i));
    snprintf(p, sizeof p, "%s/exefs/main.npdm", d);
    put(p, m, sizeof m);
    if (romfs_bytes) {
        mkp("%s/romfs/StageData", d);
        static uint8_t z[8192];
        snprintf(p, sizeof p, "%s/romfs/StageData/x", d);
        put(p, z, romfs_bytes < sizeof z ? romfs_bytes : sizeof z);
    }
}

// ---- the fake builder
static const char k_fake[] =
    "#!/bin/sh\n"
    "work= out= id= resume=0 prog=\n"
    "while [ $# -gt 0 ]; do case $1 in --work) work=$2; shift;; --out) out=$2; shift;; --id) id=$2; shift;; --progress) prog=$2; shift;; --resume) resume=1;; esac; shift; done\n"
    "exec 3>\"$prog\"\n"   /* (the engine's named pipe, winand P3: --progress {progress}) */
    "mode=${FAKE_MODE:-ok}; n=${FAKE_UNITS:-6}; d=${FAKE_DELAY:-0.01}\n"
    "echo \"call resume=$resume\" >> \"$work/calls.log\"\n"
    "printf 'nxp\\t1\\n' >&3\n"
    "[ \"$mode\" = hang ] && { sleep 30; exit 0; }\n"
    "[ \"$mode\" = proto2 ] && { printf 'nxp\\t2\\n' >&3; sleep 5; exit 0; }\n"
    "printf 'phase\\tcompile\\tRecompiling the game code\\n' >&3\n"
    "printf 'total\\tunits=%s\\n' $n >&3\n"
    "printf 'isa\\ttriple=x86_64-linux-gnu\\tcpu=-march=x86-64-v3\\n' >&3\n"
    "i=0\n"
    "while [ $i -lt $n ]; do\n"
    "  i=$((i+1))\n"
    "  if [ -f \"$work/u$i.o\" ]; then echo \"skip $i\"; else sleep $d; : > \"$work/u$i.o\"; echo \"built $i\"; fi\n"
    "  printf 'done\\tunits=%s\\trunning=1\\n' $i >&3\n"
    "  printf 'code\\tmodule=main\\tmod_in=4096\\tmod_out=%s\\tmod_units=%s/%s\\tout=%s\\n' $((i*1000)) $i $n $((i*1500000)) >&3\n"
    "  if [ -n \"$FAKE_HOLD\" ] && [ $i -eq 4 ]; then w=0; while [ ! -e \"$FAKE_HOLD\" ] && [ $w -lt 6000 ]; do sleep 0.02; w=$((w+1)); done; fi\n"
    "  if [ \"$mode\" = fail ] && [ $i -eq 3 ]; then printf 'fail\\tcompile\\tu3.c: error: boom\\n' >&3; echo 'u3.c:1: error: boom'; exit 5; fi\n"
    "done\n"
    "[ \"$mode\" = noid ] && exit 0\n"
    "printf 'gamelib' > \"$out\"; printf '%s\\n' \"$id\" > \"$out.id\"\n"
    "printf 'ok\\tlib=%s\\tseconds=1\\n' \"$out\" >&3\n"
    "exit 0\n";

// ---- a settings list (the port's aggregator stands in)
static int32_t g_val[3] = {0, 1, 0};   // setup_jobs, shader_prewarm, hud
static const SetdescChoice k_jobs[] = {{0, "Auto", "auto"}, {1, "Quiet", "quiet"}, {2, "Fastest", "fastest"}};
static const SetdescItem k_items[] = {
    {sizeof(SetdescItem), 0, SETDESC_ENUM, SETDESC_F_RESTART | SETDESC_F_SETUP, SETDESC_AUD_PLAYER, 1, "setup_jobs", "SETUP_JOBS",
     "Build speed", "system", "How many compile jobs", NULL, 0, 2, 1, 0, 0, k_jobs, 3, NULL, NULL, NULL, NULL},
    {sizeof(SetdescItem), 1, SETDESC_BOOL, SETDESC_F_RESTART | SETDESC_F_SETUP, SETDESC_AUD_PLAYER, 2, "shader_prewarm", "PREWARM",
     "Prepare shaders now", "video", "Minutes of setup against first-sight stutter", NULL, 0, 1, 1, 1, 0, NULL, 0, NULL, NULL, NULL, NULL},
    {sizeof(SetdescItem), 2, SETDESC_BOOL, 0, SETDESC_AUD_PLAYER, 3, "hud", "HUD", "HUD", "video", "not a setup row", NULL, 0, 1, 1, 0, 0, NULL, 0, NULL, NULL, NULL, NULL},
};
static int32_t l_get(void *c, uint32_t id, int32_t *v) { (void)c; *v = g_val[id]; return 0; }
static int32_t l_set(void *c, uint32_t id, int32_t v, uint32_t o) { (void)c; (void)o; g_val[id] = v; return 0; }
static int32_t l_set_text(void *c, uint32_t id, const char *t, uint32_t o) {
    (void)c; (void)o;
    if (id == 0) { for (int i = 0; i < 3; i++) if (!strcmp(k_jobs[i].text, t)) { g_val[0] = i; return 0; } return -2; }
    g_val[id] = atoi(t);
    return 0;
}
static SetdescList g_list = {sizeof(SetdescList), NXGLUE_ABI, "port", "game", NULL, k_items, 3, sizeof(SetdescItem), NULL,
                             l_get, l_set, NULL, l_set_text, NULL, NULL, NULL};
static const SetdescList *const g_lists[] = {&g_list};

// ---- the test port
static int g_call_runs;
// test-held steps (a case that must SEE a phase: a build that outruns a starved test thread would skip it, load-dependent): the CALL step
// waits for the file g_hold_romfs, the fake builder (FAKE_HOLD) after its 4th unit; the case creates the file once it has seen the state.
// The wait is bounded only to end a hang (about 2 min), never a sync by time.
static char g_hold_romfs[1100];
static int hold_wait(const char *path, const SyshostSetupIo *io) {
    for (int i = 0; i < 6000 && access(path, F_OK) != 0; i++) { if (io->cancelled(io)) return -1; usleep(20000); }
    return 0;
}
static uint32_t romfs_run(void *ctx, const SyshostSetupIo *io, char *why, size_t n) {
    (void)ctx; (void)why; (void)n;
    char p[1024];
    snprintf(p, sizeof p, "%s/romfs-runs", th_tmpdir());
    FILE *f = fopen(p, "a");
    if (f) { fputs("run\n", f); fclose(f); }
    if (g_hold_romfs[0] && hold_wait(g_hold_romfs, io) != 0) return (uint32_t)SYSHOST_SETUP_E_CANCELLED;
    for (int i = 1; i <= 5; i++) {
        if (io->cancelled(io)) return (uint32_t)SYSHOST_SETUP_E_CANCELLED;
        usleep(2000);
        io->progress(io, (uint64_t)i, 5, "Indexing the game data");
    }
    g_call_runs++;
    return 0;
}
static uint32_t shaders_run(void *ctx, const SyshostSetupIo *io, char *why, size_t n) {
    (void)ctx; (void)why; (void)n;
    io->progress(io, 1, 1, NULL);
    return 0;
}
static const char *const k_argv[] = {"{builder}/fakebuild", "--work", "{work}", "--out", "{lib}", "--id", "{id}", "--jobs", "{jobs}", "{resume}",
                                     "--progress", "{progress}", NULL};
static const SyshostSetupPhase k_phases[] = {
    {sizeof(SyshostSetupPhase), SYSHOST_SETUP_CALL, 0, "romfs", "Indexing the game data", NULL, NULL, romfs_run, NULL},
    {sizeof(SyshostSetupPhase), SYSHOST_SETUP_EXEC, SYSHOST_SETUP_PH_CODE | SYSHOST_SETUP_PH_RESUMABLE, "code", "Recompiling the game code", NULL, k_argv, NULL, NULL},
    {sizeof(SyshostSetupPhase), SYSHOST_SETUP_CALL, SYSHOST_SETUP_PH_OPTIONAL, "shaders", "Preparing shaders", "shader_prewarm", NULL, shaders_run, NULL},
};
static const uint8_t k_ids1[1][8] = {{0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88}};
static const uint8_t k_ids2[2][8] = {{0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88}, {0xa1, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8}};
static const char *const k_names1[] = {"1.4.0"};
static const char *const k_names2[] = {"1.4.0", "1.5.0"};
static const SyshostSetupKnown k_other[] = {{{1, 2, 3, 4, 5, 6, 7, 8}, "1.3.0"}, {{0}, NULL}};
static const uint32_t k_secs[] = {2, 30, 1};
static SyshostSetupHints g_hints = {sizeof(SyshostSetupHints), 0, 1000, 5000, 0, 100, 0, 0, 0, k_secs};
static char g_data[600], g_lib[700], g_dump[600], g_builder[600], g_roots_dir[600], g_mountinfo[700], g_empty_block[700];
static SyshostSetupPort g_port;
static SyshostSetupFacts g_facts;
static const char *g_builders[2];
static const char *g_roots[2];
static char g_logbuf[1 << 16];
static size_t g_loglen;
static void cap_log(void *u, const char *line) {
    (void)u;
    size_t l = strlen(line);
    if (g_loglen + l + 2 < sizeof g_logbuf) { memcpy(g_logbuf + g_loglen, line, l); g_loglen += l; g_logbuf[g_loglen++] = '\n'; g_logbuf[g_loglen] = 0; }
}
static int log_has(const char *s) { return strstr(g_logbuf, s) != NULL; }

static void setup_world(int two_versions) {
    const char *t = th_tmpdir();
    snprintf(g_data, sizeof g_data, "%s/data", t);
    snprintf(g_lib, sizeof g_lib, "%s/game.so", g_data);
    snprintf(g_roots_dir, sizeof g_roots_dir, "%s/roms", t);
    snprintf(g_dump, sizeof g_dump, "%s/games/MyGame", g_roots_dir);
    snprintf(g_builder, sizeof g_builder, "%s/builder", t);
    mkp("%s", g_data);
    mkp("%s", g_builder);
    mkp("%s/games", g_roots_dir);
    char p[1024];
    snprintf(p, sizeof p, "%s/fakebuild", g_builder);
    put(p, k_fake, sizeof k_fake - 1);
    chmod(p, 0755);
    snprintf(g_mountinfo, sizeof g_mountinfo, "%s/mountinfo", t);
    put(g_mountinfo, "", 0);
    snprintf(g_empty_block, sizeof g_empty_block, "%s/sysblock", t);
    mkp("%s", g_empty_block);
    memset(&g_port, 0, sizeof g_port);
    g_port.size = sizeof g_port;
    g_port.game = "Test Game";
    g_port.app_version = "0.2.3";
    g_port.expect = (SyshostDumpExpect){.size = sizeof(SyshostDumpExpect), .title_id = "0100000000abc000",
                                        .n_build_ids = two_versions ? 2 : 1, .build_ids = two_versions ? k_ids2 : k_ids1,
                                        .romfs_marker = "StageData", .romfs_floor = 4000, .measure_dir = 1};
    g_port.version_names = two_versions ? k_names2 : k_names1;
    g_port.other = k_other;
    g_port.data_dir = g_data, g_port.lib_path = g_lib, g_port.lib_id = "ID1";
    g_port.phases = k_phases, g_port.n_phases = 3;
    g_port.hints = &g_hints;
    g_port.lists = g_lists, g_port.n_lists = 1;
    g_val[0] = 0, g_val[1] = 1, g_val[2] = 0;
    memset(&g_facts, 0, sizeof g_facts);
    g_facts.size = sizeof g_facts, g_facts.cores = 8, g_facts.mem_available_mb = 16000, g_facts.disk_free_bytes = 100000000000ull;
    g_facts.temp_c = 50, g_facts.mountinfo = g_mountinfo, g_facts.sys_block = g_empty_block;
    g_builders[0] = g_builder, g_builders[1] = NULL;
    g_roots[0] = g_roots_dir, g_roots[1] = NULL;
    g_loglen = 0, g_logbuf[0] = 0;
    unsetenv("ROMS");
    unsetenv("FAKE_MODE");
    unsetenv("FAKE_UNITS");
    unsetenv("FAKE_HOLD");
    g_hold_romfs[0] = 0;
    unsetenv("FAKE_DELAY");
    nxglue_debug_setenv("NXGLUE_DEBUG_SCRIPT:setup_script", NULL);
    nxglue_debug_setenv("NXGLUE_DEBUG_SCRIPT:setup_fail", NULL);
}
static SyshostSetupCfg cfg(void) {
    return (SyshostSetupCfg){.size = sizeof(SyshostSetupCfg), .roots = g_roots, .builder_dirs = g_builders, .target = "x86_64-linux-gnu",
                             .log = cap_log, .facts = &g_facts, .scan_ms = 3000, .quiet_ms = 2000, .hang_ms = 400, .resume_ms = 100,
                             .recheck_ms = 100};
}

// ---- driving
static SyshostSetupView g_v;
static uint32_t tick(SyshostSetup *s) { uint32_t r = syshost_setup_tick(s, 0, &g_v); return r; }
// ticks until the page (or a tick result other than RUN); returns the last tick result
static uint32_t until(SyshostSetup *s, uint32_t page, int max_ms) {
    for (int t = 0; t < max_ms; t += 5) {
        uint32_t r = tick(s);
        if (g_v.page == page || r != SYSHOST_SETUP_T_RUN) return r;
        usleep(5000);
    }
    return SYSHOST_SETUP_T_RUN;
}
// like until(), but the bound is wall time: until() counts 5 ms steps, so under load a slow fake builder (a forked sleep per unit)
// outlasts its nominal bound. Ends on the page, on a tick result other than RUN, or on the deadline (a hang), never earlier.
static uint32_t until_wall(SyshostSetup *s, uint32_t page, int max_s) {
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (;;) {
        uint32_t r = tick(s);
        if (g_v.page == page || r != SYSHOST_SETUP_T_RUN) return r;
        clock_gettime(CLOCK_MONOTONIC, &t1);
        if (t1.tv_sec - t0.tv_sec > max_s) return SYSHOST_SETUP_T_RUN;
        usleep(5000);
    }
}
static void nav(SyshostSetup *s, uint32_t ev) {
    SyshostSetupNav n = {.size = sizeof n, .events = ev, .select = -1};
    CHECK(syshost_setup_input(s, &n) == 0);
    tick(s);
}
static void pick(SyshostSetup *s, const char *path) {
    SyshostSetupNav n = {.size = sizeof n, .select = -1, .path = path};
    CHECK(syshost_setup_input(s, &n) == 0);
    tick(s);
}
static int row_of(const char *text) {   // the absolute index of the row whose text starts with text
    for (uint32_t i = 0; i < g_v.n_rows; i++) if (!strncmp(g_v.rows[i].text, text, strlen(text))) return (int)(g_v.row_first + i);
    return -1;
}
static void choose(SyshostSetup *s, const char *text) {
    int r = row_of(text);
    CHECKF(r >= 0, "no row '%s' on page %u", text, g_v.page);
    SyshostSetupNav n = {.size = sizeof n, .select = r, .activate = 1};
    CHECK(syshost_setup_input(s, &n) == 0);
    tick(s);
}
static int body_has(const char *t) {
    if (strstr(g_v.title, t)) return 1;
    for (uint32_t i = 0; i < g_v.n_body; i++) if (strstr(g_v.body[i], t)) return 1;
    return 0;
}
// the auto-scan runs on its own thread and its time box is wall time, so under load it may or may not find the dump in
// time (scan_ms = 1 raced: PG_FOUND or not). Wait until the scan has settled, then open the picker from whichever page.
static void open_picker(SyshostSetup *s) {
    for (int i = 0; i < 6000; i++) {   // bounded only to end a hang; the scan stops itself after scan_ms
        tick(s);
        if (g_v.page == SYSHOST_SETUP_PG_FOUND || body_has("No game files found")) break;
        usleep(1000);
    }
    choose(s, g_v.page == SYSHOST_SETUP_PG_FOUND ? "Choose another folder" : "Choose a folder");
}
static uint32_t check_state(void) {
    SyshostSetupReport r = {.size = sizeof r};
    CHECK(syshost_setup_check(&g_port, &r) == 0);
    return r.state;
}
static int count_in(const char *path, const char *word) {
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    char line[512];
    int n = 0;
    while (fgets(line, sizeof line, f)) if (strstr(line, word)) n++;
    fclose(f);
    return n;
}
static int file_count(const char *rel, const char *word) {
    char p[1024];
    snprintf(p, sizeof p, "%s/%s", g_data, rel);
    return count_in(p, word);
}
// a full first setup through the pages: pick -> options -> review -> build -> done
static void full_build(void) {
    SyshostSetupCfg c = cfg();
    SyshostSetup *s = NULL;
    CHECK(syshost_setup_open(&g_port, &c, &s) == 0);
    tick(s);
    pick(s, g_dump);
    CHECK_EQ(g_v.page, SYSHOST_SETUP_PG_OPTIONS);
    choose(s, "Continue");
    CHECK_EQ(g_v.page, SYSHOST_SETUP_PG_REVIEW);
    choose(s, "Start");
    CHECK_EQ(until(s, SYSHOST_SETUP_PG_DONE, 20000), SYSHOST_SETUP_T_BOOT);
    syshost_setup_close(s);
}

// ---- states
static void t_no_dump_welcome(void) {
    setup_world(0);
    CHECK_EQ(check_state(), SYSHOST_SETUP_NEED_SETUP);
    SyshostSetupCfg c = cfg();
    SyshostSetup *s = NULL;
    CHECK(syshost_setup_open(&g_port, &c, &s) == 0);
    tick(s);
    CHECK_EQ(g_v.page, SYSHOST_SETUP_PG_WELCOME);
    EXPECT(row_of("Find my game files") >= 0 && row_of("Choose a folder") >= 0 && row_of("Quit") >= 0);
    for (int i = 0; i < 400 && !body_has("No game files found"); i++) { usleep(5000); tick(s); }
    EXPECT(body_has("No game files found"));
    EXPECT(log_has("[setup] page welcome"));
    choose(s, "Quit");
    EXPECT_EQ(tick(s), SYSHOST_SETUP_T_QUIT);
    syshost_setup_close(s);
}
static void t_scan_finds_dump(void) {
    setup_world(0);
    dump(g_dump, BID_A, TITLE, 5000);
    SyshostSetupCfg c = cfg();
    SyshostSetup *s = NULL;
    CHECK(syshost_setup_open(&g_port, &c, &s) == 0);
    CHECK_EQ(until(s, SYSHOST_SETUP_PG_FOUND, 3000), SYSHOST_SETUP_T_RUN);
    CHECK_EQ(g_v.page, SYSHOST_SETUP_PG_FOUND);
    EXPECT(strstr(g_v.rows[0].text, "1.4.0") != NULL);
    EXPECT_EQ(g_v.rows[0].icon, SYSHOST_SETUP_ICON_GAME);
    nav(s, SYSHOST_SETUP_NAV_ACCEPT);
    CHECK_EQ(g_v.page, SYSHOST_SETUP_PG_OPTIONS);
    syshost_setup_close(s);
    SyshostSetupReport r = {.size = sizeof r};
    CHECK(syshost_setup_check(&g_port, &r) == 0);
    EXPECT_EQ(r.state, SYSHOST_SETUP_NEED_BUILD);
    EXPECT_STR(r.dump_dir, g_dump);
}
static void problem_case(const char *name, uint32_t want, const char *text) {
    SyshostSetupCfg c = cfg();
    SyshostSetup *s = NULL;
    CHECK(syshost_setup_open(&g_port, &c, &s) == 0);
    tick(s);
    char p[1024];
    snprintf(p, sizeof p, "%s/%s", th_tmpdir(), name);
    pick(s, p);
    if (g_v.page != SYSHOST_SETUP_PG_PROBLEM || g_v.problem != want) printf("    %s: page %u problem %u, want %u\n", name, g_v.page, g_v.problem, want);
    EXPECT_EQ(g_v.page, SYSHOST_SETUP_PG_PROBLEM);
    EXPECT_EQ(g_v.problem, want);
    EXPECT(row_of("Choose another folder") >= 0);
    // row 93: terse by default (the safe zone panel: cause + action), the details key shows the verbose page in place
    EXPECT_EQ(g_v.layout, SYSHOST_SETUP_LAYOUT_PANEL);
    EXPECT(row_of("Details") >= 0 && strstr(g_v.footer, "X/Tab: details"));
    nav(s, SYSHOST_SETUP_NAV_DETAILS);
    EXPECT_EQ(g_v.page, SYSHOST_SETUP_PG_PROBLEM);
    EXPECT_EQ(g_v.layout, SYSHOST_SETUP_LAYOUT_FULL);
    EXPECT(row_of("Fewer details") >= 0 && strstr(g_v.footer, "X/Tab: less"));
    if (text) { if (!body_has(text)) printf("    %s: no '%s' in '%s' / '%s'\n", name, text, g_v.title, g_v.body[0]); EXPECT(body_has(text)); }
    // H8: the no-screen text is the verbose problem page's own (title and body, line by line; the page adds more lines)
    SyshostSetupView x = {.size = sizeof x};
    EXPECT_EQ(syshost_setup_explain(&g_port, p, &x), want);
    EXPECT_EQ(x.page, SYSHOST_SETUP_PG_PROBLEM);
    EXPECT_EQ(x.problem, want);
    EXPECT(!strcmp(x.title, g_v.title));
    EXPECT(x.n_body <= g_v.n_body);
    for (uint32_t i = 0; i < x.n_body && i < g_v.n_body; i++) EXPECT(!strcmp(x.body[i], g_v.body[i]));
    syshost_setup_close(s);
}
static void t_problem_pages(void) {
    setup_world(0);
    char p[1024];
    const char *t = th_tmpdir();
    snprintf(p, sizeof p, "%s/old", t); dump(p, BID_OLD, TITLE, 5000);
    snprintf(p, sizeof p, "%s/other", t); dump(p, BID_A, 0x0100000000DEF000ull, 5000);
    snprintf(p, sizeof p, "%s/noromfs", t); dump(p, BID_A, TITLE, 0);
    snprintf(p, sizeof p, "%s/small", t); dump(p, BID_A, TITLE, 100);
    mkp("%s/empty/a/b", t);
    mkp("%s/pkg", t); putf(t, "pkg/game.nsp", "x");   // a packaged copy: extract it first (we have no keys, no import)
    snprintf(p, sizeof p, "%s/unknown", t); dump(p, BID_B, TITLE, 5000);
    problem_case("old", SYSHOST_SETUP_PR_WRONG_VERSION, "Found 1.3.0, this build needs 1.4.0");
    problem_case("unknown", SYSHOST_SETUP_PR_WRONG_VERSION, "A1A2A3A4A5A6A7A8");
    problem_case("other", SYSHOST_SETUP_PR_WRONG_GAME, "0100000000DEF000");
    problem_case("noromfs", SYSHOST_SETUP_PR_INCOMPLETE, "romfs");
    problem_case("small", SYSHOST_SETUP_PR_UPDATE_ONLY, "update without the base game");
    problem_case("empty", SYSHOST_SETUP_PR_NOT_FOUND, "No game files here");
    problem_case("pkg", SYSHOST_SETUP_PR_PACKAGED, "packaged");
    problem_case("missing", SYSHOST_SETUP_PR_NOT_FOUND, NULL);
    mkp("%s/noexefs/romfs/StageData", t);   // romfs/ without exefs/
    problem_case("noexefs", SYSHOST_SETUP_PR_NOT_FOUND, "No game files here");
}
// H8: syshost_setup_explain without an engine: no folder chosen, a good dump, bad arguments; no lock or journal made
static void t_explain(void) {
    setup_world(0);
    SyshostSetupView x = {.size = sizeof x};
    EXPECT_EQ(syshost_setup_explain(&g_port, NULL, &x), SYSHOST_SETUP_PR_NOT_FOUND);
    EXPECT(!strcmp(x.title, "No game files here") && strstr(x.body[0], "no folder chosen") && strstr(x.body[1], "exefs/"));
    dump(g_dump, BID_A, TITLE, 5000);
    EXPECT_EQ(syshost_setup_explain(&g_port, g_dump, &x), 0);
    EXPECT_EQ(x.page, SYSHOST_SETUP_PG_DONE);
    EXPECT(strstr(x.body[0], "MyGame") != NULL);
    SyshostSetupView small = {.size = 8};
    EXPECT_EQ(syshost_setup_explain(&g_port, g_dump, &small), SYSHOST_SETUP_E_INVALID);
    EXPECT_EQ(syshost_setup_explain(NULL, g_dump, &x), SYSHOST_SETUP_E_INVALID);
    EXPECT(SYSHOST_EXIT_NO_GAMEDATA == 3 && SYSHOST_EXIT_NO_GAMECODE == 4 && SYSHOST_EXIT_DATA_ROOT == 5);
}
static void t_problem_recheck(void) {   // a folder filled in from another machine while the page is open
    setup_world(0);
    char p[1024];
    snprintf(p, sizeof p, "%s/later", th_tmpdir());
    mkp("%s", p);
    SyshostSetupCfg c = cfg();
    SyshostSetup *s = NULL;
    CHECK(syshost_setup_open(&g_port, &c, &s) == 0);
    tick(s);
    pick(s, p);
    CHECK_EQ(g_v.problem, SYSHOST_SETUP_PR_NOT_FOUND);
    dump(p, BID_A, TITLE, 5000);
    until(s, SYSHOST_SETUP_PG_OPTIONS, 2000);
    EXPECT_EQ(g_v.page, SYSHOST_SETUP_PG_OPTIONS);
    syshost_setup_close(s);
}

static void t_build_phases_ready_relaunch(void) {
    setup_world(0);
    dump(g_dump, BID_A, TITLE, 5000);
    SyshostSetupCfg c = cfg();
    SyshostSetup *s = NULL;
    setenv("FAKE_UNITS", "8", 1);
    setenv("FAKE_DELAY", "0.03", 1);
    // the steps hold until this case has seen them (see g_hold_romfs): no dependence on how fast the test thread ticks
    char hold1[1100], hold2[1100];
    snprintf(hold1, sizeof hold1, "%s/hold-romfs", th_tmpdir());
    snprintf(hold2, sizeof hold2, "%s/hold-build", th_tmpdir());
    snprintf(g_hold_romfs, sizeof g_hold_romfs, "%s", hold1);
    setenv("FAKE_HOLD", hold2, 1);
    CHECK(syshost_setup_open(&g_port, &c, &s) == 0);
    tick(s);
    pick(s, g_dump);
    CHECK_EQ(g_v.page, SYSHOST_SETUP_PG_OPTIONS);
    // the options page: only the flagged rows, then Continue; Right changes the value through the list
    EXPECT_EQ(g_v.n_rows, 3);
    EXPECT_STR(g_v.rows[0].text, "Build speed");
    EXPECT_STR(g_v.rows[0].value, "Auto");
    nav(s, SYSHOST_SETUP_NAV_RIGHT);
    EXPECT_STR(g_v.rows[0].value, "Quiet");
    EXPECT_EQ(g_val[0], 1);
    choose(s, "Continue");
    CHECK_EQ(g_v.page, SYSHOST_SETUP_PG_REVIEW);
    EXPECT(body_has("3 steps, about") && body_has("rough estimate"));   // terse: one line
    EXPECT_EQ(g_v.layout, SYSHOST_SETUP_LAYOUT_PANEL);
    nav(s, SYSHOST_SETUP_NAV_DETAILS);   // verbose: the steps listed
    EXPECT(body_has("1. Indexing the game data") && body_has("2. Recompiling the game code") && body_has("3. Preparing shaders"));
    EXPECT(body_has("rough estimate"));
    EXPECT_EQ(g_v.layout, SYSHOST_SETUP_LAYOUT_FULL);
    nav(s, SYSHOST_SETUP_NAV_DETAILS);
    choose(s, "Start");
    CHECK_EQ(g_v.page, SYSHOST_SETUP_PG_BUILDING);
    int seen1 = 0, seen2 = 0, seen3 = 0, counted = 0, rel1 = 0, rel2 = 0;
    int32_t last = 0, backwards = 0;
    uint32_t r = SYSHOST_SETUP_T_RUN;
    for (int i = 0; i < 4000 && r == SYSHOST_SETUP_T_RUN; i++) {
        r = tick(s);
        if (g_v.page == SYSHOST_SETUP_PG_BUILDING) {
            if (strstr(g_v.phase, "Step 1 of 3")) seen1 = 1;
            if (seen1 && !rel1) { put(hold1, "", 0); rel1 = 1; }   // step 1 seen: let the index step end
            if (strstr(g_v.phase, "Step 2 of 3: Recompiling")) seen2 = 1;
            if (strstr(g_v.phase, "Step 3 of 3")) seen3 = 1;
            if (strstr(g_v.count, " of 8")) counted = 1;
            if (seen2 && counted && !rel2) { put(hold2, "", 0); rel2 = 1; }   // step 2 and its count seen: let the build go on
            if (g_v.progress_permille < last) backwards = 1;
            last = g_v.progress_permille;
        }
        usleep(2000);
    }
    CHECK_EQ(r, SYSHOST_SETUP_T_BOOT);
    EXPECT_EQ(g_v.page, SYSHOST_SETUP_PG_DONE);
    EXPECT(body_has("Starting Test Game"));
    EXPECT(seen1 && seen2 && counted);
    (void)seen3;   // the shader step is quick: it may pass between two ticks
    EXPECT(!backwards);
    syshost_setup_close(s);
    // the pair is in place, the journal agrees, the jobs came from the Quiet row (half of 8 cores)
    char id[64];
    CHECK(su_read_id(g_lib, id, sizeof id) == 0);
    EXPECT_STR(id, "ID1");
    EXPECT(log_has("(jobs 4)"));
    EXPECT(file_count("setup/timings.tsv", "code") == 1);
    CHECK_EQ(check_state(), SYSHOST_SETUP_READY);
    // relaunch: no page, no window: the first tick boots
    g_loglen = 0, g_logbuf[0] = 0;
    CHECK(syshost_setup_open(&g_port, &c, &s) == 0);
    EXPECT_EQ(tick(s), SYSHOST_SETUP_T_BOOT);
    EXPECT(!log_has("page welcome") && !log_has("page review"));
    syshost_setup_close(s);
    // a setting that feeds a phase changed later in the menu: only that phase runs again
    g_val[1] = 0;
    CHECK_EQ(check_state(), SYSHOST_SETUP_READY);   // shaders off: the phase is not needed
    g_val[1] = 1;
    CHECK_EQ(check_state(), SYSHOST_SETUP_READY);   // back on, same key: still done
}

// A SKIPPABLE CALL phase (r35, the binder's "Preparing graphics"): its detail rows in the verbose view while it runs, the
// building page's Skip row, and Skip = the phase counts as done and the game boots (the port finishes the work itself)
static int g_gfx_runs, g_gfx_saw_cancel;
static uint32_t gfx_run(void *ctx, const SyshostSetupIo *io, char *why, size_t n) {
    (void)ctx; (void)why; (void)n;
    g_gfx_runs++;
    CHECK(io->size >= sizeof *io && io->detail);
    io->detail(io, 0, "Pipelines: 3 of 9 prepared (7 build threads)");
    io->detail(io, 2, "Pipeline cache: 1.5 MB");
    io->detail(io, 9, "ignored");   // (past the rows: dropped)
    for (int i = 0; i < 20000; i++) {   // (until the player skips it: about 40 s at most)
        if (io->cancelled(io)) { g_gfx_saw_cancel = 1; return (uint32_t)SYSHOST_SETUP_E_CANCELLED; }
        io->progress(io, 3, 9, NULL);
        usleep(2000);
    }
    return 0;
}
static const SyshostSetupPhase k_phases_gfx[] = {
    {sizeof(SyshostSetupPhase), SYSHOST_SETUP_EXEC, SYSHOST_SETUP_PH_CODE | SYSHOST_SETUP_PH_RESUMABLE, "code", "Recompiling the game code", NULL, k_argv, NULL, NULL},
    {sizeof(SyshostSetupPhase), SYSHOST_SETUP_CALL, SYSHOST_SETUP_PH_SKIPPABLE, "graphics", "Preparing graphics", NULL, NULL, gfx_run, NULL},
};
static const uint32_t k_secs_gfx[] = {30, 5};
static void t_skip_phase(void) {
    setup_world(0);
    g_port.phases = k_phases_gfx, g_port.n_phases = 2;
    SyshostSetupHints h = g_hints;
    h.seconds = k_secs_gfx;
    g_port.hints = &h;
    dump(g_dump, BID_A, TITLE, 5000);
    SyshostSetupCfg c = cfg();
    SyshostSetup *s = NULL;
    setenv("FAKE_UNITS", "4", 1);
    setenv("FAKE_DELAY", "0.01", 1);
    g_gfx_runs = g_gfx_saw_cancel = 0;
    CHECK(syshost_setup_open(&g_port, &c, &s) == 0);
    tick(s);
    pick(s, g_dump);
    if (g_v.page == SYSHOST_SETUP_PG_OPTIONS) choose(s, "Continue");
    CHECK_EQ(g_v.page, SYSHOST_SETUP_PG_REVIEW);
    choose(s, "Start");
    CHECK_EQ(g_v.page, SYSHOST_SETUP_PG_BUILDING);
    int in_gfx = 0;
    for (int i = 0; i < 4000 && !in_gfx; i++) {
        tick(s);
        in_gfx = strstr(g_v.phase, "Step 2 of 2: Preparing graphics") && g_gfx_runs;
        usleep(2000);
    }
    CHECK(in_gfx);
    int has_skip = 0;
    for (uint32_t i = 0; i < g_v.n_rows; i++) if (!strcmp(g_v.rows[i].text, "Skip (finish while playing)")) has_skip = 1;
    EXPECT(has_skip);
    nav(s, SYSHOST_SETUP_NAV_DETAILS);   // verbose: the phase's own rows under the build facts
    for (int i = 0; i < 50 && !body_has("Pipelines: 3 of 9 prepared"); i++) { tick(s); usleep(2000); }
    EXPECT(body_has("Pipelines: 3 of 9 prepared (7 build threads)") && body_has("Pipeline cache: 1.5 MB") && !body_has("ignored"));
    nav(s, SYSHOST_SETUP_NAV_DETAILS);
    choose(s, "Skip (finish while playing)");
    uint32_t r = SYSHOST_SETUP_T_RUN;
    for (int i = 0; i < 4000 && r == SYSHOST_SETUP_T_RUN; i++) { r = tick(s); usleep(2000); }
    CHECK_EQ(r, SYSHOST_SETUP_T_BOOT);
    EXPECT(g_gfx_saw_cancel && log_has("phase graphics: skipped by the player") && log_has("phase graphics: done"));
    syshost_setup_close(s);
    CHECK_EQ(check_state(), SYSHOST_SETUP_READY);   // (skipped counts as done: the next launch boots, the game finishes it)
    // a phase that is not SKIPPABLE offers no Skip row (the code phase): checked on the first phase's page above
}
// r35 test hooks: wait:phase:<id> holds the script until that phase runs, then skip
static void t_skip_script(void) {
    setup_world(0);
    g_port.phases = k_phases_gfx, g_port.n_phases = 2;
    SyshostSetupHints h = g_hints;
    h.seconds = k_secs_gfx;
    g_port.hints = &h;
    dump(g_dump, BID_A, TITLE, 5000);
    setenv("FAKE_UNITS", "4", 1);
    setenv("FAKE_DELAY", "0.01", 1);
    g_gfx_runs = g_gfx_saw_cancel = 0;
    char sc[1200];
    snprintf(sc, sizeof sc, "0:pick:%s,0:wait:options,0:down,0:down,0:accept,0:wait:review,0:accept,0:wait:phase:graphics,0:skip,0:wait:done", g_dump);
    nxglue_debug_setenv("NXGLUE_DEBUG_SCRIPT:setup_script", sc);
    SyshostSetupCfg c = cfg();
    SyshostSetup *s = NULL;
    CHECK(syshost_setup_open(&g_port, &c, &s) == 0);
    EXPECT_EQ(until(s, SYSHOST_SETUP_PG_DONE, 20000), SYSHOST_SETUP_T_BOOT);
    syshost_setup_close(s);
    EXPECT(g_gfx_runs && g_gfx_saw_cancel && log_has("phase graphics: skipped by the player"));
}

static void t_cancel_then_resume(void) {
    setup_world(0);
    dump(g_dump, BID_A, TITLE, 5000);
    setenv("FAKE_UNITS", "30", 1);
    setenv("FAKE_DELAY", "0.03", 1);
    SyshostSetupCfg c = cfg();
    c.hang_ms = 5000;
    SyshostSetup *s = NULL;
    CHECK(syshost_setup_open(&g_port, &c, &s) == 0);
    tick(s);
    pick(s, g_dump);
    choose(s, "Continue");
    choose(s, "Start");
    for (int i = 0; i < 4000; i++) { tick(s); if (strstr(g_v.count, "8 of 30")) break; usleep(2000); }
    CHECK(strstr(g_v.count, " of 30") != NULL);
    nav(s, SYSHOST_SETUP_NAV_BACK);
    CHECK_EQ(g_v.page, SYSHOST_SETUP_PG_CANCEL);
    EXPECT(body_has("Finished work is kept"));
    choose(s, "Stop");
    CHECK_EQ(until(s, SYSHOST_SETUP_PG_REVIEW, 5000), SYSHOST_SETUP_T_RUN);
    CHECK_EQ(g_v.page, SYSHOST_SETUP_PG_REVIEW);
    EXPECT(body_has("Stopped at"));
    EXPECT(body_has("2 steps, about"));   // the romfs step is done and stays done (code + shaders left)
    nav(s, SYSHOST_SETUP_NAV_DETAILS);
    EXPECT(body_has("1. Recompiling"));
    nav(s, SYSHOST_SETUP_NAV_DETAILS);
    syshost_setup_close(s);
    // next launch: the in-progress marker is still there -> RESUME, auto-continue, done units skipped
    CHECK_EQ(check_state(), SYSHOST_SETUP_RESUME);
    CHECK(syshost_setup_open(&g_port, &c, &s) == 0);
    tick(s);
    CHECK_EQ(g_v.page, SYSHOST_SETUP_PG_RESUME);
    EXPECT(body_has("Continue where it stopped"));
    CHECK_EQ(until(s, SYSHOST_SETUP_PG_DONE, 20000), SYSHOST_SETUP_T_BOOT);
    syshost_setup_close(s);
    char p[1024];
    snprintf(p, sizeof p, "%s/setup/work/calls.log", g_data);
    EXPECT_EQ(count_in(p, "resume=1"), 1);
    EXPECT(file_count("setup/code.log", "skip") >= 5);
    EXPECT_EQ(file_count("setup/code.log", "built"), 30);
    snprintf(p, sizeof p, "%s/romfs-runs", th_tmpdir());
    EXPECT_EQ(count_in(p, "run"), 1);
    EXPECT_EQ(check_state(), SYSHOST_SETUP_READY);
}

static void t_crash_resume(void) {   // kill -9 of the app mid-build: the journal and the objects survive, the tool stops
    setup_world(0);
    dump(g_dump, BID_A, TITLE, 5000);
    setenv("FAKE_UNITS", "40", 1);
    setenv("FAKE_DELAY", "0.03", 1);
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        SyshostSetupCfg c = cfg();
        c.hang_ms = 5000;
        SyshostSetup *s = NULL;
        if (syshost_setup_open(&g_port, &c, &s) != 0) _exit(3);
        tick(s);
        pick(s, g_dump);
        choose(s, "Continue");
        choose(s, "Start");
        for (int i = 0; i < 4000; i++) { tick(s); if (strstr(g_v.count, "10 of 40")) raise(SIGKILL); usleep(2000); }
        _exit(4);
    }
    int st;
    waitpid(pid, &st, 0);
    CHECK(WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL);
    usleep(300000);   // PDEATHSIG: the tool's group ends
    char p[1024];
    snprintf(p, sizeof p, "%s/setup/code.log", g_data);
    int built = count_in(p, "built");
    usleep(300000);
    EXPECT_EQ(count_in(p, "built"), built);   // nothing builds after the app died
    EXPECT(built >= 10 && built < 40);
    CHECK_EQ(check_state(), SYSHOST_SETUP_RESUME);
    SyshostSetupCfg c = cfg();
    c.hang_ms = 5000;
    SyshostSetup *s = NULL;
    CHECK(syshost_setup_open(&g_port, &c, &s) == 0);
    CHECK_EQ(until(s, SYSHOST_SETUP_PG_DONE, 20000), SYSHOST_SETUP_T_BOOT);
    syshost_setup_close(s);
    EXPECT_EQ(count_in(p, "built"), 40);
    EXPECT(count_in(p, "skip") >= 10);
    EXPECT_EQ(check_state(), SYSHOST_SETUP_READY);
}

static void t_error_then_retry(void) {
    setup_world(0);
    dump(g_dump, BID_A, TITLE, 5000);
    setenv("FAKE_MODE", "fail", 1);
    SyshostSetupCfg c = cfg();
    SyshostSetup *s = NULL;
    CHECK(syshost_setup_open(&g_port, &c, &s) == 0);
    tick(s);
    pick(s, g_dump);
    choose(s, "Continue");
    choose(s, "Start");
    CHECK_EQ(until(s, SYSHOST_SETUP_PG_FAILED, 10000), SYSHOST_SETUP_T_RUN);
    CHECK_EQ(g_v.page, SYSHOST_SETUP_PG_FAILED);
    // terse (row 93): the cause and the action in the safe zone, Try again / Details / Quit
    EXPECT_EQ(g_v.layout, SYSHOST_SETUP_LAYOUT_PANEL);
    EXPECT(body_has("u3.c: error: boom") && body_has("X/Tab"));
    EXPECT(!body_has("u3.c:1: error: boom"));
    EXPECT(row_of("Try again") >= 0 && row_of("Details") >= 0 && row_of("Quit") >= 0 && row_of("Change options") < 0);
    // verbose: the step, the log and its tail
    nav(s, SYSHOST_SETUP_NAV_X);
    EXPECT_EQ(g_v.layout, SYSHOST_SETUP_LAYOUT_FULL);
    EXPECT(body_has("Step: code"));
    EXPECT(body_has("u3.c: error: boom"));
    EXPECT(body_has("u3.c:1: error: boom"));   // the log tail
    EXPECT(row_of("Try again") >= 0 && row_of("Fewer details") >= 0 && row_of("Change options") >= 0);
    syshost_setup_close(s);
    // a reported failure clears the in-progress marker: the next launch shows FAILED (Retry), not RESUME
    CHECK_EQ(check_state(), SYSHOST_SETUP_NEED_BUILD);
    CHECK(syshost_setup_open(&g_port, &c, &s) == 0);
    tick(s);
    CHECK_EQ(g_v.page, SYSHOST_SETUP_PG_FAILED);
    setenv("FAKE_MODE", "ok", 1);
    choose(s, "Try again");
    CHECK_EQ(until(s, SYSHOST_SETUP_PG_DONE, 20000), SYSHOST_SETUP_T_BOOT);
    syshost_setup_close(s);
    EXPECT_EQ(check_state(), SYSHOST_SETUP_READY);
}
static void t_hang_and_protocol(void) {
    setup_world(0);
    dump(g_dump, BID_A, TITLE, 5000);
    setenv("FAKE_MODE", "hang", 1);
    SyshostSetupCfg c = cfg();
    SyshostSetup *s = NULL;
    CHECK(syshost_setup_open(&g_port, &c, &s) == 0);
    tick(s);
    pick(s, g_dump);
    choose(s, "Continue");
    choose(s, "Start");
    CHECK_EQ(until(s, SYSHOST_SETUP_PG_FAILED, 10000), SYSHOST_SETUP_T_RUN);
    EXPECT(body_has("hangs"));
    setenv("FAKE_MODE", "proto2", 1);
    choose(s, "Try again");
    CHECK_EQ(until(s, SYSHOST_SETUP_PG_FAILED, 10000), SYSHOST_SETUP_T_RUN);
    EXPECT(body_has("protocol 2"));
    setenv("FAKE_MODE", "noid", 1);   // success without the library: never a loop, FAILED
    choose(s, "Try again");
    CHECK_EQ(until(s, SYSHOST_SETUP_PG_FAILED, 10000), SYSHOST_SETUP_T_RUN);
    EXPECT(body_has("wrote no library"));
    syshost_setup_close(s);
    EXPECT_EQ(check_state(), SYSHOST_SETUP_NEED_BUILD);
}
static void t_forced_fail(void) {
    setup_world(0);
    dump(g_dump, BID_A, TITLE, 5000);
    nxglue_debug_setenv("NXGLUE_DEBUG_SCRIPT:setup_fail", "romfs");
    SyshostSetupCfg c = cfg();
    SyshostSetup *s = NULL;
    CHECK(syshost_setup_open(&g_port, &c, &s) == 0);
    tick(s);
    pick(s, g_dump);
    choose(s, "Continue");
    choose(s, "Start");
    CHECK_EQ(until(s, SYSHOST_SETUP_PG_FAILED, 5000), SYSHOST_SETUP_T_RUN);
    EXPECT(body_has("forced by NXGLUE_DEBUG_SCRIPT=setup_fail=romfs"));
    syshost_setup_close(s);
}

// ---- app update, dump moved, library + id pair, versions, settings migration
static void t_app_update_auto_rebuild(void) {
    setup_world(0);
    dump(g_dump, BID_A, TITLE, 5000);
    full_build();
    // a runtime-only change (same GAMELIB_ID): nothing to do
    g_port.app_version = "0.2.4";
    CHECK_EQ(check_state(), SYSHOST_SETUP_READY);
    // a new GAMELIB_ID: code only, at once, no welcome, no question for the dump
    g_port.lib_id = "ID2";
    CHECK_EQ(check_state(), SYSHOST_SETUP_UPDATE);
    EXPECT_EQ(syshost_setup_update_policy(&g_port), SYSHOST_SETUP_UPDATE_REBUILD);
    g_loglen = 0, g_logbuf[0] = 0;
    SyshostSetupCfg c = cfg();
    SyshostSetup *s = NULL;
    CHECK(syshost_setup_open(&g_port, &c, &s) == 0);
    tick(s);
    // the first tick may land after the fake builder finished (a loaded host stalls this thread): then the page is already DONE
    CHECK(g_v.page == SYSHOST_SETUP_PG_BUILDING || g_v.page == SYSHOST_SETUP_PG_DONE);
    if (g_v.page == SYSHOST_SETUP_PG_BUILDING) {
        EXPECT(body_has("Updating Test Game"));
        EXPECT(row_of("Cancel") >= 0);
    }
    CHECK_EQ(until(s, SYSHOST_SETUP_PG_DONE, 20000), SYSHOST_SETUP_T_BOOT);
    syshost_setup_close(s);
    EXPECT(!log_has("page welcome") && !log_has("page pick"));
    char p[1024], id[64];
    snprintf(p, sizeof p, "%s/romfs-runs", th_tmpdir());
    EXPECT_EQ(count_in(p, "run"), 1);   // the romfs step did not run again
    CHECK(su_read_id(g_lib, id, sizeof id) == 0);
    EXPECT_STR(id, "ID2");
    EXPECT_EQ(check_state(), SYSHOST_SETUP_READY);
}
static void t_dump_gone(void) {
    setup_world(0);
    dump(g_dump, BID_A, TITLE, 5000);
    full_build();
    char moved[1024];
    snprintf(moved, sizeof moved, "%s/moved", th_tmpdir());
    CHECK(rename(g_dump, moved) == 0);   // the USB stick is out
    CHECK_EQ(check_state(), SYSHOST_SETUP_DUMP_GONE);
    g_port.lib_id = "ID2";                // and an app update came in meanwhile
    CHECK_EQ(check_state(), SYSHOST_SETUP_DUMP_GONE);
    g_loglen = 0, g_logbuf[0] = 0;
    SyshostSetupCfg c = cfg();
    SyshostSetup *s = NULL;
    CHECK(syshost_setup_open(&g_port, &c, &s) == 0);
    tick(s);
    CHECK_EQ(g_v.page, SYSHOST_SETUP_PG_PROBLEM);
    CHECK_EQ(g_v.problem, SYSHOST_SETUP_PR_DUMP_GONE);
    EXPECT(body_has("Game files not found") && body_has(g_dump));
    EXPECT(row_of("Find them again") >= 0 && row_of("Choose another folder") >= 0);
    EXPECT(!log_has("page welcome"));
    CHECK(rename(moved, g_dump) == 0);    // plugged back in: the 5 s re-check (100 ms here) picks it up
    until(s, SYSHOST_SETUP_PG_OPTIONS, 3000);
    EXPECT_EQ(g_v.page, SYSHOST_SETUP_PG_OPTIONS);
    syshost_setup_close(s);
    // "Find them again" with the files at a new place under a root
    CHECK(rename(g_dump, moved) == 0);
    char again[1024];
    snprintf(again, sizeof again, "%s/games/Elsewhere", g_roots_dir);
    CHECK(rename(moved, again) == 0);
    CHECK(syshost_setup_open(&g_port, &c, &s) == 0);
    tick(s);
    CHECK_EQ(g_v.problem, SYSHOST_SETUP_PR_DUMP_GONE);
    choose(s, "Find them again");
    until(s, SYSHOST_SETUP_PG_OPTIONS, 3000);
    EXPECT_EQ(g_v.page, SYSHOST_SETUP_PG_OPTIONS);
    syshost_setup_close(s);
    SyshostSetupReport r = {.size = sizeof r};
    CHECK(syshost_setup_check(&g_port, &r) == 0);
    EXPECT_STR(r.dump_dir, again);
}
static void t_publish_pair_recovery(void) {
    setup_world(0);
    dump(g_dump, BID_A, TITLE, 5000);
    full_build();
    char sd[700], n[800], ni[800], fi[800];
    snprintf(sd, sizeof sd, "%s/setup", g_data);
    snprintf(n, sizeof n, "%s.new", g_lib);
    snprintf(ni, sizeof ni, "%s.new.id", g_lib);
    snprintf(fi, sizeof fi, "%s.id", g_lib);
    SuJournal j;
    // a crash after the journal line, before any rename (the new id matches this app): roll forward
    g_port.lib_id = "ID2";
    CHECK(su_journal_read(sd, &j) == 0);
    snprintf(j.publish, sizeof j.publish, "%s", g_lib);
    CHECK(su_journal_write(sd, &j) == 0);
    put(n, "gamelib2", 8);
    put(ni, "ID2\n", 4);
    CHECK_EQ(check_state(), SYSHOST_SETUP_READY);
    EXPECT(access(n, F_OK) != 0 && access(ni, F_OK) != 0);
    // torn: the library renamed, the id not yet
    g_port.lib_id = "ID3";
    CHECK(su_journal_read(sd, &j) == 0);
    snprintf(j.publish, sizeof j.publish, "%s", g_lib);
    CHECK(su_journal_write(sd, &j) == 0);
    put(g_lib, "gamelib3", 8);
    put(ni, "ID3\n", 4);
    CHECK_EQ(check_state(), SYSHOST_SETUP_READY);
    char id[64];
    CHECK(su_read_id(g_lib, id, sizeof id) == 0);
    EXPECT_STR(id, "ID3");
    // a pair for another app: rolled back, the installed pair kept, the code phase must run
    CHECK(su_journal_read(sd, &j) == 0);
    snprintf(j.publish, sizeof j.publish, "%s", g_lib);
    CHECK(su_journal_write(sd, &j) == 0);
    put(n, "junk", 4);
    put(ni, "ID9\n", 4);
    CHECK_EQ(check_state(), SYSHOST_SETUP_READY);
    EXPECT(access(n, F_OK) != 0 && access(ni, F_OK) != 0);
    CHECK(su_read_id(g_lib, id, sizeof id) == 0);
    EXPECT_STR(id, "ID3");
    // a torn pair on disk (library without its id) is "needs rebuild", never a load attempt
    unlink(fi);
    EXPECT_EQ(check_state(), SYSHOST_SETUP_NEED_BUILD);
}
static void t_two_versions(void) {
    setup_world(1);
    dump(g_dump, BID_A, TITLE, 5000);
    char v2[1024];
    snprintf(v2, sizeof v2, "%s/games/Updated", g_roots_dir);
    dump(v2, BID_B, TITLE, 5000);
    full_build();
    SyshostSetupReport r = {.size = sizeof r};
    CHECK(syshost_setup_check(&g_port, &r) == 0);
    CHECK_EQ(r.state, SYSHOST_SETUP_READY);
    EXPECT(strstr(r.lib, "game-1122334455667788.so") != NULL);
    char lib_a[600];
    snprintf(lib_a, sizeof lib_a, "%s", r.lib);
    // the player switches to the other version (the journal points at the other folder): its own library
    char sd[700];
    snprintf(sd, sizeof sd, "%s/setup", g_data);
    SuJournal j;
    CHECK(su_journal_read(sd, &j) == 0);
    snprintf(j.dump, sizeof j.dump, "%s", v2);
    CHECK(su_journal_write(sd, &j) == 0);
    CHECK_EQ(check_state(), SYSHOST_SETUP_NEED_BUILD);
    SyshostSetupCfg c = cfg();
    SyshostSetup *s = NULL;
    CHECK(syshost_setup_open(&g_port, &c, &s) == 0);
    tick(s);
    CHECK_EQ(g_v.page, SYSHOST_SETUP_PG_REVIEW);
    nav(s, SYSHOST_SETUP_NAV_DETAILS);
    EXPECT(body_has("Recompiling"));
    choose(s, "Start");
    CHECK_EQ(until(s, SYSHOST_SETUP_PG_DONE, 20000), SYSHOST_SETUP_T_BOOT);
    syshost_setup_close(s);
    CHECK(syshost_setup_check(&g_port, &r) == 0);
    EXPECT(strstr(r.lib, "game-a1a2a3a4a5a6a7a8.so") != NULL);
    EXPECT(access(lib_a, F_OK) == 0);     // both kept
    // back to the first version: its code is still there
    CHECK(su_journal_read(sd, &j) == 0);
    snprintf(j.dump, sizeof j.dump, "%s", g_dump);
    CHECK(su_journal_write(sd, &j) == 0);
    SyshostSetupReport r2 = {.size = sizeof r2};
    CHECK(syshost_setup_check(&g_port, &r2) == 0);
    EXPECT_EQ(r2.state, SYSHOST_SETUP_READY);   // every phase keeps its state per version: the switch back costs nothing
    EXPECT(strstr(r2.lib, "game-1122334455667788.so") != NULL);
}
static int mig_call(void *ctx, const char *ini) {
    (void)ctx;
    FILE *f = fopen(ini, "a");
    if (!f) return -1;
    fputs("[video]\nscale=0.67\n", f);
    fclose(f);
    return 0;
}
static void t_settings_migration(void) {
    char ini[1024], fresh[1024], buf[4096];
    snprintf(ini, sizeof ini, "%s/port.ini", th_tmpdir());
    snprintf(fresh, sizeof fresh, "%s/fresh.ini", th_tmpdir());
    // a fixture in the previous release's form
    static const char fixture[] = "[video]\nvsync=1\nold_hud=1\n[system]\nlanguage=fr\nunknown_key=kept\n";
    put(ini, fixture, sizeof fixture - 1);
    static const SyshostSetupMigration m[] = {
        {"r0_2_2_vsync_rename", SYSHOST_SETUP_MIG_RENAME, 0, "video", "vsync", "present_mode", NULL},
        {"r0_2_2_drop_old_hud", SYSHOST_SETUP_MIG_DROP, 0, "video", "old_hud", NULL, NULL},
        {"r0_2_3_scale", SYSHOST_SETUP_MIG_CALL, 0, NULL, NULL, NULL, mig_call},
    };
    CHECK_EQ(syshost_setup_migrate(ini, m, 3, NULL), 3);
    FILE *f = fopen(ini, "r");
    CHECK(f != NULL);
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    buf[n] = 0;
    fclose(f);
    EXPECT(strstr(buf, "present_mode=1") != NULL);
    EXPECT(strstr(buf, "vsync=") == NULL && strstr(buf, "\nold_hud=") == NULL);
    EXPECT(strstr(buf, "unknown_key=kept") != NULL && strstr(buf, "language=fr") != NULL);
    EXPECT(strstr(buf, "scale=0.67") != NULL);
    EXPECT(strstr(buf, "[migrated]") != NULL && strstr(buf, "r0_2_2_vsync_rename=1") != NULL && strstr(buf, "r0_2_3_scale=1") != NULL);
    CHECK_EQ(syshost_setup_migrate(ini, m, 3, NULL), 0);   // marked: never again
    // a fresh install marks every step without running any
    CHECK_EQ(syshost_setup_migrate(fresh, m, 3, NULL), 0);
    EXPECT_EQ(count_in(fresh, "=1"), 3);
    EXPECT_EQ(count_in(fresh, "scale"), 1);   // only the marker line
}
// review F11 (11-21): the CALL step's own write of the ini goes through a temp file and a rename (a new file), never an
// in-place rewrite that a power loss would leave empty
static ino_t g_ino_at_call;
static int mig_call_ino(void *ctx, const char *ini) {
    (void)ctx;
    struct stat st;
    g_ino_at_call = stat(ini, &st) == 0 ? st.st_ino : 0;
    return 0;
}
static void t_settings_migration_call_atomic(void) {
    char ini[1024], tmp[1100];
    snprintf(ini, sizeof ini, "%s/port.ini", th_tmpdir());
    snprintf(tmp, sizeof tmp, "%s.tmp", ini);
    static const char fixture[] = "[video]\nvsync=1\n";
    put(ini, fixture, sizeof fixture - 1);
    struct stat st;
    CHECK(stat(ini, &st) == 0);
    ino_t before = st.st_ino;
    static const SyshostSetupMigration m[] = {{"r0_9_call", SYSHOST_SETUP_MIG_CALL, 0, NULL, NULL, NULL, mig_call_ino}};
    CHECK_EQ(syshost_setup_migrate(ini, m, 1, NULL), 1);
    EXPECT(g_ino_at_call != 0 && g_ino_at_call != before);
    EXPECT(access(tmp, F_OK) != 0);   // (no temp file left)
    EXPECT_EQ(count_in(ini, "vsync=1"), 1);
}

// ---- guards, lock, facts, roots, ETA, script, the settings flag
static void t_no_builder_no_space(void) {
    setup_world(0);
    dump(g_dump, BID_A, TITLE, 5000);
    SyshostSetupCfg c = cfg();
    const char *none[] = {NULL};
    c.builder_dirs = none;
    SyshostSetup *s = NULL;
    CHECK(syshost_setup_open(&g_port, &c, &s) == 0);
    tick(s);
    pick(s, g_dump);
    choose(s, "Continue");
    choose(s, "Start");
    EXPECT_EQ(g_v.problem, SYSHOST_SETUP_PR_NO_BUILDER);
    EXPECT(body_has("not installed"));
    syshost_setup_close(s);
    c = cfg();
    g_facts.mem_available_mb = 2000;
    g_hints.ram_floor_mb = 3000;
    CHECK(syshost_setup_open(&g_port, &c, &s) == 0);
    tick(s);
    choose(s, "Start");
    EXPECT_EQ(g_v.problem, SYSHOST_SETUP_PR_NO_BUILDER);
    EXPECT(body_has("3000 MB"));
    syshost_setup_close(s);
    g_hints.ram_floor_mb = 0;
    g_facts.mem_available_mb = 16000;
    g_facts.disk_free_bytes = 1000000;
    g_hints.disk_bytes = 3000000000ull;
    CHECK(syshost_setup_open(&g_port, &c, &s) == 0);
    tick(s);
    choose(s, "Start");
    EXPECT_EQ(g_v.problem, SYSHOST_SETUP_PR_NO_SPACE);
    EXPECT(body_has("3.0 GB"));
    syshost_setup_close(s);
    g_hints.disk_bytes = 0;
}
static void t_lock_busy(void) {
    setup_world(0);
    dump(g_dump, BID_A, TITLE, 5000);
    full_build();
    char sd[700];
    snprintf(sd, sizeof sd, "%s/setup", g_data);
    int pfd[2];
    CHECK(pipe(pfd) == 0);
    pid_t pid = fork();
    if (pid == 0) { int fd = su_lock(sd); char c = fd >= 0 ? 'y' : 'n'; if (write(pfd[1], &c, 1) != 1) _exit(1); pause(); _exit(0); }
    char ch = 0;
    CHECK(read(pfd[0], &ch, 1) == 1 && ch == 'y');
    EXPECT_EQ(check_state(), SYSHOST_SETUP_BUSY);
    SyshostSetupCfg c = cfg();
    SyshostSetup *s = NULL;
    CHECK(syshost_setup_open(&g_port, &c, &s) == 0);
    tick(s);
    EXPECT_EQ(g_v.page, SYSHOST_SETUP_PG_BUSY);
    kill(pid, SIGKILL);
    waitpid(pid, NULL, 0);
    EXPECT_EQ(until(s, SYSHOST_SETUP_PG_DONE, 2000), SYSHOST_SETUP_T_BOOT);   // the other window closed: READY
    syshost_setup_close(s);
}
static void t_jobs_formula(void) {
    SuFacts f = {.cores = 8, .has_fan = 0, .mem_mb = 16000};
    EXPECT_EQ(su_jobs(&f, 0, 900), 4);    // no fan: at most 4
    f.has_fan = 1;
    EXPECT_EQ(su_jobs(&f, 0, 900), 8);
    EXPECT_EQ(su_jobs(&f, 1, 900), 4);    // quiet
    f.mem_mb = 3500;                      // (3500 - 1536) / 900 = 2
    EXPECT_EQ(su_jobs(&f, 2, 900), 2);
    f.mem_mb = 1000;
    EXPECT_EQ(su_jobs(&f, 0, 900), 1);
}
static void t_mount_roots(void) {
    const char *t = th_tmpdir();
    char mi[1024], sb[1024];
    snprintf(sb, sizeof sb, "%s/sys/block", t);
    mkp("%s/sdb", sb);
    putf(sb, "sdb/removable", "1\n");
    mkp("%s/mmcblk0", sb);
    putf(sb, "mmcblk0/removable", "0\n");
    mkp("%s/media/usb stick", t);
    mkp("%s/media/emmc", t);
    snprintf(mi, sizeof mi, "%s/mountinfo", t);
    char text[4096];
    snprintf(text, sizeof text,
             "22 1 0:21 / /proc rw,nosuid - proc proc rw\n"
             "30 1 8:1 / / rw - ext4 /dev/sda1 rw\n"
             "40 1 8:17 / %s/media/usb\\040stick rw - vfat /dev/sdb1 rw\n"
             "41 1 179:1 / %s/media/emmc rw - ext4 /dev/mmcblk0p1 rw\n"
             "42 1 0:50 / /sys/fs/cgroup rw - cgroup2 cgroup2 rw\n", t, t);
    putf(t, "mountinfo", text);
    SuRoot r[8];
    int n = su_mounts(mi, sb, r, 8);
    CHECK_EQ(n, 2);
    EXPECT(strstr(r[0].path, "usb stick") != NULL);
    EXPECT_STR(r[0].label, "usb stick (USB)");
    EXPECT_EQ(r[0].removable, 1);
    EXPECT_STR(r[1].label, "emmc");
    EXPECT_EQ(r[1].removable, 0);
}
static uint32_t g_hid_calls, g_hid_last;
static void hid_cb(void *u, uint32_t on) { (void)u; g_hid_calls++, g_hid_last = on; }
// dot folders reachable with a pad (Select), and a Steam root that resolves the symlinks, the Flatpak install and
// the library folders in libraryfolders.vdf
static void t_hidden_steam(void) {
    setup_world(0);
    const char *t = th_tmpdir();
    char home[700], real[700], lib[700], vdf[1200];
    snprintf(home, sizeof home, "%s/fakehome", t);
    snprintf(real, sizeof real, "%s/.local/share/Steam", home);
    snprintf(lib, sizeof lib, "%s/sdcard/SteamLibrary", t);
    mkp("%s/steamapps/common/Hidden Dump/.stash/deep", real);
    mkp("%s/.steam", home);
    mkp("%s/steamapps", lib);
    mkp("%s/.var/app/com.valvesoftware.Steam/.local/share/Steam/steamapps", home);
    char lnk[900];
    snprintf(lnk, sizeof lnk, "%s/.steam/steam", home);
    CHECK_EQ(symlink(real, lnk), 0);
    snprintf(vdf, sizeof vdf, "\"libraryfolders\"\n{\n\t\"0\"\n\t{\n\t\t\"path\"\t\t\"%s\"\n\t}\n\t\"1\"\n\t{\n\t\t\"path\"\t\t\"%s\"\n\t}\n}\n", real, lib);
    char vd[900];
    snprintf(vd, sizeof vd, "%s/steamapps", real);
    putf(vd, "libraryfolders.vdf", vdf);
    g_facts.home = home;
    SuRoot r[16];
    SyshostSetupCfg c = cfg();
    int n = su_roots(&c, g_data, r, 16);
    int steam = -1, flat = -1, libi = -1, steams = 0;
    for (int i = 0; i < n; i++) {
        if (!strcmp(r[i].label, "Steam")) steam = i, steams++;
        if (!strcmp(r[i].label, "Steam (Flatpak)")) flat = i;
        if (!strcmp(r[i].label, "Steam library")) libi = i;
    }
    CHECK(steam >= 0);
    EXPECT_EQ(steams, 1);                          // ~/.steam/steam and ~/.local/share/Steam are one root
    EXPECT_STR(r[steam].path, real);               // the real folder, not the symlink
    EXPECT(flat >= 0);
    EXPECT(libi >= 0 && strstr(r[libi].path, "SteamLibrary"));   // the second library; the first is the install itself
    // the pad: Select shows dot folders, A enters one; the port hears about it
    SyshostSetupCfg c2 = cfg();
    c2.hidden_changed = hid_cb;
    c2.scan_ms = 1;
    SyshostSetup *s = NULL;
    CHECK(syshost_setup_open(&g_port, &c2, &s) == 0);
    open_picker(s);
    choose(s, "Steam");
    choose(s, "steamapps");
    choose(s, "common");
    choose(s, "Hidden Dump");
    EXPECT(row_of(".stash") < 0);
    nav(s, SYSHOST_SETUP_NAV_HIDDEN);
    EXPECT_EQ(g_hid_calls, 1);
    EXPECT_EQ(g_hid_last, 1);
    EXPECT(strstr(g_v.footer, "Select hidden") != NULL);
    CHECK(row_of(".stash") >= 0);
    choose(s, ".stash");
    EXPECT(row_of("deep") >= 0);
    nav(s, SYSHOST_SETUP_NAV_HIDDEN);
    EXPECT_EQ(g_hid_last, 0);
    syshost_setup_close(s);
    c2.show_hidden = 1;                            // the saved choice at open
    CHECK(syshost_setup_open(&g_port, &c2, &s) == 0);
    open_picker(s);
    choose(s, "Steam");
    choose(s, "steamapps");
    choose(s, "common");
    choose(s, "Hidden Dump");
    EXPECT(row_of(".stash") >= 0);
    syshost_setup_close(s);
    g_facts.home = NULL;
}
static void t_browse(void) {
    setup_world(0);
    dump(g_dump, BID_A, TITLE, 5000);
    mkp("%s/games/.hidden", g_roots_dir);
    mkp("%s/games/Another", g_roots_dir);
    SyshostSetupCfg c = cfg();
    c.scan_ms = 1;
    SyshostSetup *s = NULL;
    CHECK(syshost_setup_open(&g_port, &c, &s) == 0);
    open_picker(s);
    CHECK_EQ(g_v.page, SYSHOST_SETUP_PG_PICK);
    EXPECT_EQ(g_v.layout, SYSHOST_SETUP_LAYOUT_FULL);
    EXPECT(g_v.n_rows >= 2);   // the roots: the given root and the port folder
    EXPECT_EQ(g_v.rows[0].icon, SYSHOST_SETUP_ICON_DRIVE);
    nav(s, SYSHOST_SETUP_NAV_ACCEPT);             // into roms/
    choose(s, "games");
    EXPECT(row_of("Another") >= 0 && row_of("MyGame") >= 0 && row_of(".hidden") < 0);
    int g = row_of("MyGame");
    EXPECT_EQ(g_v.rows[g - (int)g_v.row_first].icon, SYSHOST_SETUP_ICON_GAME);
    nav(s, SYSHOST_SETUP_NAV_BACK);               // up to roms/
    EXPECT(row_of("games") >= 0);
    choose(s, "games");
    nav(s, SYSHOST_SETUP_NAV_X);                  // use games/: the dump is found below it (depth 4)
    EXPECT_EQ(g_v.page, SYSHOST_SETUP_PG_OPTIONS);
    syshost_setup_close(s);
}
static void t_eta_monotone(void) {
    SuEta e;
    memset(&e, 0, sizeof e);
    e.n = 3, e.expect[0] = 10, e.expect[1] = 100, e.expect[2] = 10;
    su_eta_reset(&e);
    uint32_t last = 0;
    int back = 0;
    double t = 0;
    // phase 0 normal; phase 1 with a total that grows mid-way (the fraction drops: the bar must not)
    e.cur = 0;
    for (int i = 0; i <= 10; i++, t += 1) { su_eta_sample(&e, t, i, i / 10.0); uint32_t p = su_eta_permille(&e); back |= p < last; last = p; }
    e.actual[0] = 10;
    e.cur = 1;
    for (int i = 0; i <= 100; i++, t += 1) {
        double f = i < 50 ? i / 100.0 : (i - 25) / 100.0 * 0.8;   // total grew at i = 50
        su_eta_sample(&e, t, i, f);
        uint32_t p = su_eta_permille(&e);
        back |= p < last;
        last = p;
        if (i == 30) { char txt[48]; su_eta_text(&e, txt, sizeof txt); EXPECT(strstr(txt, "min left") != NULL || strstr(txt, "less than") != NULL); }
    }
    EXPECT(!back);
    char txt[48];
    e.cur = 2, e.frac[1] = 1;
    su_eta_sample(&e, t, 1, 0.95);
    su_eta_text(&e, txt, sizeof txt);
    EXPECT_STR(txt, "less than a minute left");
    SuEta early;
    memset(&early, 0, sizeof early);
    early.n = 1, early.expect[0] = 100, early.cur = 0;
    su_eta_sample(&early, 5, 5, 0.5);
    su_eta_permille(&early);
    EXPECT(su_eta_left(&early) < 0);   // before 20 s: no estimate shown
}
static void t_script_hook(void) {
    setup_world(0);
    dump(g_dump, BID_A, TITLE, 5000);
    char sc[1200];
    snprintf(sc, sizeof sc, "0:pick:%s,0:wait:options,0:set:setup_jobs=fastest,0:down,0:down,0:accept,0:wait:review,0:accept,0:wait:done", g_dump);
    nxglue_debug_setenv("NXGLUE_DEBUG_SCRIPT:setup_script", sc);
    SyshostSetupCfg c = cfg();
    SyshostSetup *s = NULL;
    CHECK(syshost_setup_open(&g_port, &c, &s) == 0);
    EXPECT_EQ(until(s, SYSHOST_SETUP_PG_DONE, 20000), SYSHOST_SETUP_T_BOOT);
    syshost_setup_close(s);
    EXPECT_EQ(g_val[0], 2);
    EXPECT(log_has("[setup] | > Continue") || log_has("Continue"));
    EXPECT(log_has("(jobs 8)") || log_has("(jobs 4)"));
}
static void t_syshost_rows_flagged(void) {
    const SetdescList *L = syshost_setdesc_static(SYSHOST_MENU_SYSTEM);
    CHECK(L != NULL);
    int lang = 0, jobs = 0, region = 0;
    for (uint32_t i = 0; i < L->count; i++) {
        const SetdescItem *it = SETDESC_ITEM_AT(L, i);
        if (!strcmp(it->key, "game_language")) lang = !!(it->flags & SETDESC_F_SETUP);
        if (!strcmp(it->key, "setup_jobs")) jobs = !!(it->flags & SETDESC_F_SETUP) && it->choice_count == 3;
        if (!strcmp(it->key, "region")) region = !!(it->flags & SETDESC_F_SETUP);
    }
    EXPECT(lang && jobs && !region);
    EXPECT_EQ(SETDESC_F_KNOWN_V1 & SETDESC_F_SETUP, SETDESC_F_SETUP);
}
// row 93 (owner 11-20): terse by default, one key to verbose and back, the choice kept across pages for the session only
static void t_terse_verbose(void) {
    setup_world(0);
    // the dump lives outside the scan roots: the auto-scan thread (wall-clock, races the first tick under load) must never find it and
    // move WELCOME to FOUND; the case reaches it by pick() like a user who browsed there
    snprintf(g_dump, sizeof g_dump, "%s/picked/MyGame", th_tmpdir());
    dump(g_dump, BID_A, TITLE, 5000);
    setenv("FAKE_UNITS", "30", 1);
    setenv("FAKE_DELAY", "0.05", 1);
    SyshostSetupCfg c = cfg();
    SyshostSetup *s = NULL;
    CHECK(syshost_setup_open(&g_port, &c, &s) == 0);
    tick(s);
    // a page with no verbose view of its own: the key opens the details page and closes it again
    EXPECT_EQ(g_v.page, SYSHOST_SETUP_PG_WELCOME);
    nav(s, SYSHOST_SETUP_NAV_DETAILS);
    EXPECT_EQ(g_v.page, SYSHOST_SETUP_PG_DETAILS);
    EXPECT(strstr(g_v.footer, "X/Tab: close") != NULL);
    nav(s, SYSHOST_SETUP_NAV_X);
    EXPECT_EQ(g_v.page, SYSHOST_SETUP_PG_WELCOME);
    pick(s, g_dump);
    CHECK_EQ(g_v.page, SYSHOST_SETUP_PG_OPTIONS);
    choose(s, "Continue");
    CHECK_EQ(g_v.page, SYSHOST_SETUP_PG_REVIEW);
    EXPECT_EQ(g_v.layout, SYSHOST_SETUP_LAYOUT_PANEL);
    nav(s, SYSHOST_SETUP_NAV_DETAILS);
    EXPECT_EQ(g_v.layout, SYSHOST_SETUP_LAYOUT_FULL);
    syshost_setup_close(s);
    // never saved: the next session starts terse
    CHECK(syshost_setup_open(&g_port, &c, &s) == 0);
    tick(s);
    CHECK_EQ(g_v.page, SYSHOST_SETUP_PG_REVIEW);
    EXPECT_EQ(g_v.layout, SYSHOST_SETUP_LAYOUT_PANEL);
    choose(s, "Start");
    CHECK_EQ(g_v.page, SYSHOST_SETUP_PG_BUILDING);
    // terse: the safe zone panel with the bar; B cancels, X/Tab opens the details
    EXPECT_EQ(g_v.layout, SYSHOST_SETUP_LAYOUT_PANEL);
    EXPECT(g_v.progress_permille >= 0);
    EXPECT(strstr(g_v.footer, "B: cancel") && strstr(g_v.footer, "X/Tab: details"));
    EXPECT(!body_has("Cores "));
    nav(s, SYSHOST_SETUP_NAV_X);   // the pad's X outside the picker
    EXPECT_EQ(g_v.page, SYSHOST_SETUP_PG_BUILDING);
    EXPECT_EQ(g_v.layout, SYSHOST_SETUP_LAYOUT_FULL);
    EXPECT(g_v.progress_permille >= 0 && body_has("Cores ") && strstr(g_v.footer, "X/Tab: less"));
    // the builder's code facts (isa / code lines), one line each, updating: the target, the module, its sizes, the total
    // ("out=" is read as its own key, never as the tail of "mod_out=": the total is in MB, the module's output in KB)
    for (int i = 0; i < 5000 && !body_has("Compiled code so far: "); i++) { usleep(1000); tick(s); }
    EXPECT(body_has("Target: x86_64-linux-gnu -march=x86-64-v3"));
    EXPECT(body_has("Module: main (") && body_has(" parts compiled)"));
    EXPECT(body_has("Module code: 5 KB in the game, ") && body_has(" KB compiled so far"));
    EXPECT(body_has("Compiled code so far: ") && body_has(" MB") && !body_has("Compiled code so far: 0"));
    // the choice survives page changes: cancel? and back
    nav(s, SYSHOST_SETUP_NAV_BACK);
    CHECK_EQ(g_v.page, SYSHOST_SETUP_PG_CANCEL);
    EXPECT_EQ(g_v.layout, SYSHOST_SETUP_LAYOUT_FULL);
    nav(s, SYSHOST_SETUP_NAV_BACK);
    CHECK_EQ(g_v.page, SYSHOST_SETUP_PG_BUILDING);
    EXPECT_EQ(g_v.layout, SYSHOST_SETUP_LAYOUT_FULL);
    nav(s, SYSHOST_SETUP_NAV_DETAILS);   // and back to terse: the normal view has none of the code facts
    EXPECT_EQ(g_v.layout, SYSHOST_SETUP_LAYOUT_PANEL);
    EXPECT(!body_has("Target: ") && !body_has("Module") && !body_has("Compiled code"));
    CHECK_EQ(until_wall(s, SYSHOST_SETUP_PG_DONE, 50), SYSHOST_SETUP_T_BOOT);
    syshost_setup_close(s);
    unsetenv("FAKE_UNITS");
    unsetenv("FAKE_DELAY");
}
// the picker keeps X = "Use this folder" (the roots list: X does nothing, never the details page). Own case: a fresh
// data folder (the case above leaves a finished build, which would boot straight away).
static void t_pick_keeps_x(void) {
    setup_world(0);
    SyshostSetupCfg c = cfg();
    SyshostSetup *s = NULL;
    CHECK(syshost_setup_open(&g_port, &c, &s) == 0);
    open_picker(s);   // waits for the auto-scan to settle first: no race with its page change
    CHECK_EQ(g_v.page, SYSHOST_SETUP_PG_PICK);
    nav(s, SYSHOST_SETUP_NAV_X);
    EXPECT_EQ(g_v.page, SYSHOST_SETUP_PG_PICK);
    syshost_setup_close(s);
}
static void t_bad_args(void) {
    setup_world(0);
    SyshostSetupReport r = {.size = 4};
    EXPECT_EQ(syshost_setup_check(&g_port, &r), SYSHOST_SETUP_E_INVALID);
    SyshostSetup *s = (SyshostSetup *)1;
    EXPECT_EQ(syshost_setup_open(NULL, NULL, &s), SYSHOST_SETUP_E_INVALID);
    EXPECT(s == NULL);
    SyshostSetupPort p = g_port;
    SyshostSetupPhase bad[1] = {{sizeof(SyshostSetupPhase), SYSHOST_SETUP_EXEC, 0, "x", "x", NULL, NULL, NULL, NULL}};
    p.phases = bad, p.n_phases = 1;
    EXPECT_EQ(syshost_setup_open(&p, NULL, &s), SYSHOST_SETUP_E_INVALID);
}

static const th_case cases[] = {
    TH_CASE(t_no_dump_welcome, "setup 4.1 WELCOME"),
    TH_CASE(t_scan_finds_dump, "setup 4.1 auto-scan / FOUND"),
    TH_CASE(t_problem_pages, "setup 4.3"),
    TH_CASE(t_explain, "setup 4.3 (H8 no screen)"),
    TH_CASE(t_problem_recheck, "setup 4.3 re-check"),
    TH_CASE(t_build_phases_ready_relaunch, "setup 4.1 BUILDING / DONE / relaunch"),
    TH_CASE(t_cancel_then_resume, "setup 4.1 CANCEL / RESUME"),
    TH_CASE(t_skip_phase, "setup 4.1 SKIPPABLE phase + detail rows (r35)"),
    TH_CASE(t_skip_script, "setup test hooks: wait:phase + skip (r35)"),
    TH_CASE(t_crash_resume, "setup 4.2 crash safety"),
    TH_CASE(t_error_then_retry, "setup 4.1 FAILED"),
    TH_CASE(t_hang_and_protocol, "setup 5.2 protocol"),
    TH_CASE(t_forced_fail, "setup 2.3 NXGLUE_DEBUG_SCRIPT=setup_fail"),
    TH_CASE(t_app_update_auto_rebuild, "update policy: app update"),
    TH_CASE(t_dump_gone, "update policy: dump moved"),
    TH_CASE(t_publish_pair_recovery, "update policy: pair publish"),
    TH_CASE(t_two_versions, "update policy: library per version"),
    TH_CASE(t_settings_migration, "update policy: ini markers"),
    TH_CASE(t_settings_migration_call_atomic, "update policy: settings migration"),
    TH_CASE(t_no_builder_no_space, "setup 3.4 guards"),
    TH_CASE(t_lock_busy, "setup 4.2 lock"),
    TH_CASE(t_jobs_formula, "setup 3.4 jobs"),
    TH_CASE(t_mount_roots, "setup 4.4 roots"),
    TH_CASE(t_browse, "setup 4.4 picker"),
    TH_CASE(t_hidden_steam, "setup 4.4 hidden folders + Steam root"),
    TH_CASE(t_eta_monotone, "setup 5.4"),
    TH_CASE(t_script_hook, "setup 2.3 NXGLUE_DEBUG_SCRIPT=setup_script"),
    TH_CASE(t_syshost_rows_flagged, "setup 6 SETDESC_F_SETUP"),
    TH_CASE(t_terse_verbose, "setup row 93 terse / verbose"),
    TH_CASE(t_pick_keeps_x, "setup row 93 picker keeps X"),
    TH_CASE(t_bad_args, "setup 2.3"),
};
TH_MAIN(cases)
