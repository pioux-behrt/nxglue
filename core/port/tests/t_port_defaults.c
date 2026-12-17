// G0 (r2): a port that leaves the paths to the library passes the checks; a partial paths set is refused; the facts the defaults derive (the ini name, the window from the
// knobs); the quit saves through the effective settings layer; ENV(name) on the defaults. SPDX-License-Identifier: MIT
#include "tp.h"
#include "nxglue.h"

static char why[300];
static NxgluePort bare(void) {   // what the template port sets: names and the profile only
    NxgluePort p = tp_port();
    p.hooks = (NxgluePortHooks){0};
    return p;
}
static NxgluePortLink bare_link(void) {   // the header with the port's paths.c absent (weak) and its default host table
    NxgluePortLink l = tp_link();
    l.paths_init = NULL, l.data_root = NULL, l.resource = NULL;
    l.gfxhost_default = tp_default_inst;
    return l;
}

static void t_bare_ok(void) {
    NxgluePort p = bare();
    NxgluePortLink l = bare_link();
    CHECKF(nxglue_port_check(&p, &l, why, sizeof why) == 0, "%s", why);
}
static void t_bare_needs_default_host(void) {
    NxgluePort p = bare();
    NxgluePortLink l = bare_link();
    l.gfxhost_default = NULL;
    CHECK(nxglue_port_check(&p, &l, why, sizeof why) && strstr(why, "default host table"));
}
static void t_partial_paths(void) {
    NxgluePort p = bare();
    NxgluePortLink l = bare_link();
    l.data_root = tp_root;   // one of three: refused
    CHECK(nxglue_port_check(&p, &l, why, sizeof why) && strstr(why, "paths"));
    l = bare_link();
    l.paths_init = tp_void, l.data_root = tp_root, l.resource = tp_res;   // the port's paths.c: kept
    CHECKF(nxglue_port_check(&p, &l, why, sizeof why) == 0, "%s", why);
}
static void t_ini_name(void) {
    NxgluePort p = bare();
    char b[32];
    CHECK_STR(nxglue_port_default_ini_name(&p, b, sizeof b), "tport.ini");
    p.names.env_prefix = "CATCH";
    CHECK_STR(nxglue_port_default_ini_name(&p, b, sizeof b), "catch.ini");
    char small[8];
    nxglue_port_default_ini_name(&p, small, sizeof small);   // (truncated, still a string)
    CHECK(strlen(small) < sizeof small);
}

static const char *kv[8][2];
static const char *fake_env(const char *suffix) {
    for (int i = 0; i < 8 && kv[i][0]; i++) if (!strcmp(kv[i][0], suffix)) return kv[i][1];
    return NULL;
}
static void set_env(const char *k0, const char *v0, const char *k1, const char *v1) {
    memset(kv, 0, sizeof kv);
    if (k0) kv[0][0] = k0, kv[0][1] = v0;
    if (k1) kv[1][0] = k1, kv[1][1] = v1;
}
static void t_window_cfg(void) {
    uint32_t f; int32_t w, h;
    set_env(NULL, NULL, NULL, NULL);
    nxglue_port_default_window_cfg(fake_env, false, &f, &w, &h);
    CHECK(f == 0 && w == 1280 && h == 720);
    nxglue_port_default_window_cfg(fake_env, true, &f, &w, &h);
    CHECK(f == NXGLUE_PORT_WIN_FULLSCREEN);
    set_env("WINDOW", "1920x1080", NULL, NULL);
    nxglue_port_default_window_cfg(fake_env, true, &f, &w, &h);
    CHECK(f == 0 && w == 1920 && h == 1080);   // (a size asked for: windowed)
    set_env("WINDOW", "junk", "HIDDEN", "1");
    nxglue_port_default_window_cfg(fake_env, true, &f, &w, &h);
    CHECK(f == NXGLUE_PORT_WIN_HIDDEN && w == 1280 && h == 720);
    set_env("HIDDEN", "0", "HOST_INPUT", "script.txt");   // =0 is off; a host script is a scripted run
    nxglue_port_default_window_cfg(fake_env, false, &f, &w, &h);
    CHECK(f == NXGLUE_PORT_WIN_NO_ACTIVATE);
    set_env("NO_USER_INPUT", "0", "INPUT", "x");   // the explicit knob wins
    nxglue_port_default_window_cfg(fake_env, false, &f, &w, &h);
    CHECK(f == 0);
    set_env("PLACE", "w1-1", NULL, NULL);   // a warp run is scripted (the library rule, no port)
    nxglue_port_default_window_cfg(fake_env, false, &f, &w, &h);
    CHECK(f == NXGLUE_PORT_WIN_NO_ACTIVATE);
}
// NxgluePortInput (proposal core-rt/20261206-port-setenv-fields): knob > warp run
static void t_no_user_input(void) {
    NxgluePort p = bare();
    set_env(NULL, NULL, NULL, NULL);
    CHECK(nxglue_port_no_user_input(&p, fake_env) == -1);
    CHECK(nxglue_port_no_user_input(NULL, fake_env) == -1);
    set_env("PLACE", "w1-1", NULL, NULL);
    CHECK(nxglue_port_no_user_input(&p, fake_env) == 1);
    CHECK(nxglue_port_no_user_input(NULL, fake_env) == 1);
    set_env("DOORJUMP_TEST", "1", NULL, NULL);
    CHECK(nxglue_port_no_user_input(&p, fake_env) == 1);
    set_env("PLACE", "w1-1", "NO_USER_INPUT", "0");   // the knob wins over a warp
    CHECK(nxglue_port_no_user_input(&p, fake_env) == 0);
    set_env("PLACE", "w1-1", NULL, NULL);
    static const char *const own[] = {"STAGE", NULL};
    p.input.warp_knobs = own;
    CHECK(nxglue_port_no_user_input(&p, fake_env) == -1);   // PLACE is not this port's warp knob
    set_env("STAGE", "3", NULL, NULL);
    CHECK(nxglue_port_no_user_input(&p, fake_env) == 1);
    p.input.warp_knobs = NULL;
    set_env(NULL, NULL, NULL, NULL);
    set_env("NO_USER_INPUT", "off", NULL, NULL);
    CHECK(nxglue_port_no_user_input(&p, fake_env) == 0);
    set_env(NULL, NULL, NULL, NULL);
    CHECK(nxglue_port_no_user_input(&p, fake_env) == -1);
}
static int saves;
static void count_save(void) { saves++; }
static void t_quit_saves_effective(void) {
    NxgluePort p = bare();
    NxgluePortLink l = bare_link();
    nxglue_port__set(&p, &l);
    static const NxgluePortSettings eff = {.init = tp_init, .load = tp_load, .save = count_save};
    nxglue_port__settings = &eff;   // (port.c: the default layer)
    NxglueHooks hk = {.size = sizeof hk};
    nxglue_port_bind_quit(&hk);
    hk.quit_save(NULL);
    CHECK(saves == 1);
    nxglue_port__settings = NULL;
    nxglue_port__set(NULL, NULL);
}
static void t_env_named(void) {
    NxgluePort p = tp_port();
    NxgluePortLink l = tp_link();
    nxglue_port__set(&p, &l);
    setenv("TPORT_FOO", "7", 1);
    tp_env_value = NULL;   // (the port's layer: nothing; the environment answers)
    CHECK_STR(nxglue_port_env_named("TPORT_FOO"), "7");
    CHECK_STR(nxglue_port_env_named("FOO"), "7");
    CHECK(nxglue_port_env_named("TPORTFOO") == NULL);
    CHECK(nxglue_port_env_named(NULL) == NULL);
    unsetenv("TPORT_FOO");
    nxglue_port__set(NULL, NULL);
}
static void t_nvn_defaults(void) {
    static const char *const lib[] = {"GFXHOST_FAST_GPU_TIME=256", NULL};
    static const char *const port[] = {"GFXHOST_POOL_TEXTURES=1", "GFXHOST_FAST_GPU_TIME=0", "POOL=1", "GFXHOST_X",
                                       "GFXHOST_=1", NULL};
    char keys[4][64];
    const char *vals[4];
    uint32_t bad = 9;
    CHECK(nxglue_port_nvn_defaults(lib, NULL, keys, vals, 4, &bad) == 1 && bad == 0);   // the library's alone
    CHECK_STR(keys[0], "GFXHOST_FAST_GPU_TIME");
    CHECK_STR(vals[0], "256");
    CHECK(nxglue_port_nvn_defaults(lib, port, keys, vals, 4, &bad) == 2 && bad == 3);   // the port's replaces, adds
    CHECK_STR(keys[0], "GFXHOST_FAST_GPU_TIME");
    CHECK_STR(vals[0], "0");
    CHECK_STR(keys[1], "GFXHOST_POOL_TEXTURES");
    CHECK_STR(vals[1], "1");
    CHECK(nxglue_port_nvn_defaults(lib, port, keys, vals, 1, &bad) == 1 && bad == 4);   // cap: one skipped more
    CHECK_STR(vals[0], "0");
    NxgluePortLink l = tp_link();
    CHECK(l.nvn_defaults == NULL);   // (a header without NXGLUE_PORT_NVN_DEFAULTS: the library's alone)
}

static const th_case cases[] = {
    TH_CASE(t_bare_ok, "CONTRACTS core/port 2.1"), TH_CASE(t_bare_needs_default_host, "CONTRACTS core/port 2.1"),
    TH_CASE(t_partial_paths, "CONTRACTS core/port 2.1"), TH_CASE(t_ini_name, "CONTRACTS core/port 2.1 (settings)"),
    TH_CASE(t_window_cfg, "CONTRACTS core/port 2.1 (window)"), TH_CASE(t_quit_saves_effective, "CONTRACTS core/port 7 (D1)"),
    TH_CASE(t_env_named, "CONTRACTS core/port 6 (D10)"), TH_CASE(t_no_user_input, "CONTRACTS core/port 6 (input)"),
    TH_CASE(t_nvn_defaults, "CONTRACTS core/port 2.1 (gfx-host defaults)"),
};
TH_MAIN(cases)
