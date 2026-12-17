// G0: the quit order (D1: the counters line, then the settings, then the outputs, then nxglue's backend step and the
// end of the process), on nxglue core's fake event source; the knob lookup (D10), the reboot request and the
// <P>_REBOOT_AT test reboots (D13), the counters line (D11). SPDX-License-Identifier: MIT
#include "tu.h"
#include "tp.h"
#include "../src/nxglue_debug.h"

static char cap_path[300];
static void capture_stderr(void) {
    snprintf(cap_path, sizeof cap_path, "%s/stderr.txt", th_tmpdir());
    CHECK(freopen(cap_path, "w", stderr));
    setvbuf(stderr, NULL, _IONBF, 0);
}
static char *captured(void) {
    static char buf[8192];
    fflush(stderr);
    FILE *f = fopen(cap_path, "r");
    if (!f) return "";
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    return buf;
}
static void q_save(void) { tu_rec(strstr(captured(), "[nxrt] stats at quit: boots ") ? 'S' : 's'); }
extern void (*rt_rumble_stop_hook)(bool fatal);   // (state.c: the compat name the input glue sets)
static void q_rumble(bool fatal) { (void)fatal; tu_rec('O'); }
static void q_backend(void *c) { (void)c; tu_rec('B'); }

static void t_quit_order(void) {
    capture_stderr();
    NxgluePort p = tp_port();
    NxgluePortSettings s = tp_settings;
    s.save = q_save;
    nxglue_port__settings = &s;
    NxgluePortLink l = tp_link();
    nxglue_port__set(&p, &l);
    rt_rumble_stop_hook = q_rumble;
    NxglueConfig c = tu_config();
    nxglue_port_bind_quit(&c.hooks);
    c.hooks.quit_backend = q_backend;
    tu_start(&c);
    if (!setjmp(tu_jmp)) { nxglue_quit("test"); CHECK(!"nxglue_quit returned"); }
    CHECK_EQ(tu_terminated, 1);
    CHECK_STR(tu_log, "SOB");   // counters line before the settings, then rumble off, then gfx-host's quit, then the end
    nxglue_port__settings = NULL;
}
static void t_quit_no_rumble(void) {   // no gamepad opened: the outputs step does nothing
    NxgluePort p = tp_port();
    NxgluePortLink l = tp_link();
    nxglue_port__set(&p, &l);
    nxglue_port__settings = &tp_settings;
    rt_rumble_stop_hook = NULL;
    NxglueConfig c = tu_config();
    nxglue_port_bind_quit(&c.hooks);
    c.hooks.quit_backend = q_backend;
    tu_start(&c);
    if (!setjmp(tu_jmp)) nxglue_quit("test");
    CHECK_EQ(tu_terminated, 1);
    CHECK_STR(tu_log, "B");
    CHECK_STR(tp_log, "S");     // (the settings were saved)
    nxglue_port__settings = NULL;
}

static const char *fake_cfg_env(const char *suffix) { return !strcmp(suffix, "FROM_CFG") ? "cfg" : NULL; }
static void t_env(void) {
    NxgluePort p = tp_port();
    NxgluePortLink l = tp_link();
    nxglue_port__set(&p, &l);
    setenv("TPORT_ONLY_ENV", "env", 1);
    CHECK_STR(nxglue_port_env("ONLY_ENV"), "env");       // then the environment <P>_<suffix>
    CHECK(nxglue_port_env("UNSET") == NULL);
    CHECK(nxglue_port_env("NXGLUE_DEBUG_TEST:game_lib") == NULL);
    nxglue_port__set_setup_gamelib("/data/tport_game.so");
    CHECK_STR(nxglue_port_env("NXGLUE_DEBUG_TEST:game_lib"), "/data/tport_game.so");   // the setup's library (D10)
    nxglue_debug_setenv("NXGLUE_DEBUG_TEST:game_lib", "/mine.so");
    CHECK_STR(nxglue_port_env("NXGLUE_DEBUG_TEST:game_lib"), "/mine.so");  // a knob still wins
    nxglue_port__cfg_env = fake_cfg_env;                 // the aggregator (cfg_env), then the environment
    CHECK_STR(nxglue_port_env("FROM_CFG"), "cfg");
    CHECK_STR(nxglue_port_env("ONLY_ENV"), "env");
    char b[64];
    CHECK_STR(nxglue_port_knob_name(&p, "REEXEC", b, sizeof b), "TPORT_REEXEC");
}

void rt_request_reboot(int kind);
int rt_reboot_requested(void);
void reboot_test_frame(uint64_t frame);
static void t_reboot(void) {
    NxgluePort p = tp_port();
    NxgluePortLink l = tp_link();
    nxglue_port__set(&p, &l);
    CHECK_EQ(nxglue_port_reboot_requested(), NXGLUE_PORT_REBOOT_NONE);
    rt_request_reboot(NXGLUE_PORT_REBOOT_GAME);    // (the old name: the menu)
    CHECK_EQ(rt_reboot_requested(), NXGLUE_PORT_REBOOT_GAME);
    nxglue_port__reboot_done();
    CHECK_EQ(nxglue_port_reboot_requested(), NXGLUE_PORT_REBOOT_NONE);
    setenv("TPORT_REBOOT_AT", "3,5", 1);
    uint32_t got = 0;
    for (uint64_t f = 1; f <= 7; f++) {
        reboot_test_frame(f);
        if (nxglue_port_reboot_requested()) { got = got * 10 + (uint32_t)f; nxglue_port__reboot_done(); }
    }
    CHECK_EQ(got, 35);   // (frames 3 and 5 only)
}
static void t_stats_line(void) {
    capture_stderr();
    nxglue_port_log_stats("after teardown");
    const char *s = captured();
    CHECK(strstr(s, "[nxrt] stats after teardown: boots "));
    CHECK(strstr(s, " gate_give_ups "));
}

static const th_case cases[] = {
    TH_CASE(t_quit_order, "CONTRACTS core/port 7 (D1)"), TH_CASE(t_quit_no_rumble, "CONTRACTS core/port 7 (D1)"),
    TH_CASE(t_env, "CONTRACTS core/port 6 (D10)"), TH_CASE(t_reboot, "CONTRACTS core/port 8 (D13)"),
    TH_CASE(t_stats_line, "CONTRACTS core/port 7 (D11)"),
};
TH_MAIN(cases)
