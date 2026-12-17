// G0: the port-table fields (CONTRACTS core/port 6.3-6.5): NxgluePort.gfx / .warp checks (rc 2 at the entry), the
// lever's name, the game tick's once-per-present rule, a warp backend's input knobs, and the struct tail order (game
// values and text crawl append after these three). SPDX-License-Identifier: MIT
#include "tp.h"

static char why[300];
static int check(const NxgluePort *p) { NxgluePortLink l = tp_link(); why[0] = 0; return nxglue_port_check(p, &l, why, sizeof why); }
static const int tp_backend_obj = 1;   // (opaque to derive.c: only "set" counts)
#define TP_BACKEND ((const struct SyshostWarpBackend *)(const void *)&tp_backend_obj)
static const int tp_unlocks_obj[4];
#define TP_UNLOCKS ((const struct SyshostWarpUnlock *)(const void *)tp_unlocks_obj)
static void tp_apply(void *ctx, bool off) { (void)ctx, (void)off; }
static void tp_tick(void *cpu, uint64_t frame) { (void)cpu, (void)frame; }
static uint32_t tp_files(const struct SyshostWarpPoint *pt, NxgluePortWarpFile *out, uint32_t cap) { (void)pt, (void)out, (void)cap; return 0; }

static void t_all_zero(void) {
    NxgluePort p = tp_port();   // (the three fields left 0: as before)
    CHECKF(check(&p) == 0, "%s", why);
    p.size = (uint32_t)offsetof(NxgluePort, gfx);   // a port built before: the tail reads 0
    p.gfx.timing_class = 99, p.warp.nunlocks = 99;   // (beyond its size: never read)
    CHECKF(check(&p) == 0, "%s", why);
}
static void t_gfx_ok(void) {
    NxgluePort p = tp_port();
    p.gfx = (NxgluePortGfx){.timing_class = 2, .frame_rate_flags = 1, .fps_max = 60, .drs_lever_flags = 1,
                            .pass_rules = "ao\tAmbient occlusion\tsig:rt=1x1\tao\toff\n"};
    CHECKF(check(&p) == 0, "%s", why);
    p.gfx = (NxgluePortGfx){.timing_class = 0, .frame_rate_flags = 1};   // UNKNOWN + LIBRARY_PACES: declared
    CHECKF(check(&p) == 0, "%s", why);
    p.gfx = (NxgluePortGfx){.drs_apply = tp_apply, .drs_ctx = &p};        // a scale pin, no flags
    CHECKF(check(&p) == 0, "%s", why);
    p.gfx = (NxgluePortGfx){.timing_class = 2, .drs_lever_flags = 2};     // GPU_FROZEN, no scale pin
    CHECKF(check(&p) == 0, "%s", why);
}
static void t_gfx_refused(void) {
    NxgluePort p = tp_port();
    p.gfx.timing_class = 4;
    CHECK(check(&p) && strstr(why, "timing_class"));
    p = tp_port();
    p.gfx.frame_rate_flags = 4;
    CHECK(check(&p) && strstr(why, "frame_rate_flags"));
    p = tp_port();
    p.gfx.drs_lever_flags = 0x80;
    CHECK(check(&p) && strstr(why, "drs_lever_flags"));
    p = tp_port();
    p.gfx.drs_ctx = &p;   // a ctx with no apply and no GPU timer: no meaning
    CHECK(check(&p) && strstr(why, "drs_apply"));
    p = tp_port();
    p.gfx.drs_lever_flags = 3;   // GPU_TIMER and GPU_FROZEN together (gfx-host refuses that lever)
    CHECK(check(&p) && strstr(why, "exclusive"));
}
static void t_warp_ok(void) {
    NxgluePort p = tp_port();
    p.warp = (NxgluePortWarp){.backend = TP_BACKEND, .unlocks = TP_UNLOCKS, .nunlocks = 3, .arrive_hold = 60, .arrive_timeout = 9000};
    CHECKF(check(&p) == 0, "%s", why);
    p.warp = (NxgluePortWarp){.backend = TP_BACKEND};
    CHECKF(check(&p) == 0, "%s", why);
    p.warp.nunlocks = NXGLUE_PORT_WARP_MAX_UNLOCKS, p.warp.unlocks = TP_UNLOCKS;
    CHECKF(check(&p) == 0, "%s", why);
}
static void t_warp_refused(void) {
    NxgluePort p = tp_port();
    p.warp = (NxgluePortWarp){.backend = TP_BACKEND, .unlocks = TP_UNLOCKS, .nunlocks = NXGLUE_PORT_WARP_MAX_UNLOCKS + 1};
    CHECK(check(&p) && strstr(why, "unlocks"));
    p.warp = (NxgluePortWarp){.unlocks = TP_UNLOCKS, .nunlocks = 2};   // unlocks without a backend
    CHECK(check(&p) && strstr(why, "backend"));
    p.warp = (NxgluePortWarp){.arrive_timeout = 9000};
    CHECK(check(&p) && strstr(why, "backend"));
    p.warp = (NxgluePortWarp){.backend = TP_BACKEND, .nunlocks = 2};
    CHECK(check(&p) && strstr(why, "nunlocks"));
    p.warp = (NxgluePortWarp){.backend = TP_BACKEND, .unlocks = TP_UNLOCKS};
    CHECK(check(&p) && strstr(why, "nunlocks"));
    p.warp = (NxgluePortWarp){.backend = TP_BACKEND, .reserved = 1};
    CHECK(check(&p) && strstr(why, "reserved"));
    p.warp = (NxgluePortWarp){.files = tp_files};   // files without a backend
    CHECK(check(&p) && strstr(why, "backend"));
    p.warp = (NxgluePortWarp){.backend = TP_BACKEND, .files = tp_files};
    CHECKF(check(&p) == 0, "%s", why);
}
static void t_warp_paths(void) {
    CHECK(nxglue_port_warp_path_ok("ini/dist.ini"));
    CHECK(nxglue_port_warp_path_ok("a.txt"));
    CHECK(nxglue_port_warp_path_ok("a/b/c..d/.e"));   // (dots inside a name are fine)
    CHECK(!nxglue_port_warp_path_ok(NULL));
    CHECK(!nxglue_port_warp_path_ok(""));
    CHECK(!nxglue_port_warp_path_ok("/etc/passwd"));
    CHECK(!nxglue_port_warp_path_ok("../mods/x"));
    CHECK(!nxglue_port_warp_path_ok("ini/../../x"));
    CHECK(!nxglue_port_warp_path_ok("ini/./x"));
    CHECK(!nxglue_port_warp_path_ok("ini//x"));
    CHECK(!nxglue_port_warp_path_ok("ini/"));
    CHECK(!nxglue_port_warp_path_ok("ini\\x"));
    CHECK(!nxglue_port_warp_path_ok("C:x"));
    char longp[600];
    memset(longp, 'a', sizeof longp - 1), longp[sizeof longp - 1] = 0;
    CHECK(!nxglue_port_warp_path_ok(longp));
}
static void t_lever_name(void) {
    NxgluePort p = tp_port();
    char b[64];
    CHECK_STR(nxglue_port_lever_name(&p, b, sizeof b), "tport_lever");
    p.names.env_prefix = "TESTPORT";
    CHECK_STR(nxglue_port_lever_name(&p, b, sizeof b), "testport_lever");
    char small[10];
    CHECK(strlen(nxglue_port_lever_name(&p, small, sizeof small)) < sizeof small);   // (truncated, ended)
}
static void t_tick_rule(void) {
    CHECK(!nxglue_port_tick_due(0, 0));   // never before the first present
    CHECK(nxglue_port_tick_due(1, 0));
    CHECK(!nxglue_port_tick_due(1, 1));   // at most once per presented frame
    CHECK(nxglue_port_tick_due(2, 1));
    CHECK(nxglue_port_tick_due(5, 2));    // (frames skipped between polls: one tick)
    CHECK(nxglue_port_tick_due(1, 700));  // a counter that started over (reboot) still ticks
    CHECK(!nxglue_port_tick_due(0, 700));
}
static const char *g_set;   // the one knob suffix set ("WARP", ...)
static const char *env1(const char *s) { return g_set && !strcmp(s, g_set) ? "1-1" : NULL; }
static void t_warp_knobs(void) {
    NxgluePort p = tp_port();
    g_set = "WARP";
    CHECK(nxglue_port_no_user_input(&p, env1) == -1);   // no backend: WARP is not a warp knob
    p.warp.backend = TP_BACKEND;
    CHECK(nxglue_port_no_user_input(&p, env1) == 1);    // a backend: WARP and ROUTE join PLACE, DOORJUMP_TEST
    g_set = "ROUTE";
    CHECK(nxglue_port_no_user_input(&p, env1) == 1);
    g_set = "PLACE";
    CHECK(nxglue_port_no_user_input(&p, env1) == 1);
    static const char *const own[] = {"SCENE", NULL};
    p.input.warp_knobs = own;                            // the port's list still overrides
    g_set = "WARP";
    CHECK(nxglue_port_no_user_input(&p, env1) == -1);
    p.input.warp_knobs = NULL;
    p.size = (uint32_t)offsetof(NxgluePort, gfx);       // a shorter struct: no backend seen
    CHECK(nxglue_port_no_user_input(&p, env1) == -1);
    g_set = NULL;
}
static void t_tail_order(void) {
    CHECK(offsetof(NxgluePort, gfx) >= offsetof(NxgluePort, reserved1) + sizeof(((NxgluePort *)0)->reserved1));
    CHECK(offsetof(NxgluePort, catchup) > offsetof(NxgluePort, hook_table) && offsetof(NxgluePort, hook_table) > offsetof(NxgluePort, kernel));
    CHECK(offsetof(NxgluePort, warp) > offsetof(NxgluePort, gfx));
    CHECK(offsetof(NxgluePort, on_game_tick) > offsetof(NxgluePort, warp));
    NxgluePort p = tp_port();
    p.on_game_tick = tp_tick;
    CHECKF(check(&p) == 0, "%s", why);
}

static const th_case cases[] = {
    TH_CASE(t_all_zero, "CONTRACTS core/port 6.3-6.5"), TH_CASE(t_gfx_ok, "CONTRACTS core/port 6.3"),
    TH_CASE(t_gfx_refused, "CONTRACTS core/port 6.3"), TH_CASE(t_warp_ok, "CONTRACTS core/port 6.4"),
    TH_CASE(t_warp_refused, "CONTRACTS core/port 6.4"), TH_CASE(t_lever_name, "CONTRACTS core/port 6.3"),
    TH_CASE(t_tick_rule, "CONTRACTS core/port 6.5"), TH_CASE(t_warp_knobs, "CONTRACTS core/port 6.4 (6.1)"),
    TH_CASE(t_tail_order, "CONTRACTS core/port 6.5"), TH_CASE(t_warp_paths, "CONTRACTS core/port 6.4 (files)"),
};
TH_MAIN(cases)
