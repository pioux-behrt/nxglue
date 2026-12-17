// G0: the argument table (D6, CONTRACTS core/port 3). SPDX-License-Identifier: MIT
#include "tp.h"
#include <limits.h>

#define ARGV(...) char *argv[] = {"exe", __VA_ARGS__}; int argc = (int)(sizeof argv / sizeof argv[0])

static void t_args_default_root(void) {
    NxgluePort p = tp_port();
    char buf[PATH_MAX];
    char *argv[] = {"exe"};
    NxgluePortArgs a;
    nxglue_port_parse_args(&p, 1, argv, &a, buf, sizeof buf);
    CHECK_STR(a.root, "extracted");
    CHECK(!a.list_settings && !a.build_romfs && !a.prepare && !a.dump && !a.data_root);
}
static void t_args_options(void) {
    NxgluePort p = tp_port();
    char buf[PATH_MAX];
    ARGV("--play", "--set", "video.fullscreen=1", "--dump", "/d", "--data-root", "/r", "--prepare-shaders", "x",
         "--list-settings", "--unknown", "--build-romfs");
    NxgluePortArgs a;
    nxglue_port_parse_args(&p, argc, argv, &a, buf, sizeof buf);
    CHECK(a.list_settings);
    CHECK(a.build_romfs);
    CHECK_STR(a.dump, "/d");
    CHECK_STR(a.data_root, "/r");
    CHECK_STR(a.prepare, "x");
    CHECK_STR(a.root, "extracted");   // (--set's value is not a positional root)
}
static void t_args_positional_root(void) {
    NxgluePort p = tp_port();
    char buf[PATH_MAX], want[PATH_MAX];
    CHECK(realpath(th_tmpdir(), want));
    char *dir = (char *)th_tmpdir();
    ARGV(dir);
    NxgluePortArgs a;
    nxglue_port_parse_args(&p, argc, argv, &a, buf, sizeof buf);
    CHECK_STR(a.root, want);          // an existing folder: resolved
    char *argv2[] = {"exe", "no/such/folder"};
    nxglue_port_parse_args(&p, 2, argv2, &a, buf, sizeof buf);
    CHECK_STR(a.root, "no/such/folder");   // as given (relative to where we started)
}
static void t_args_trailing_value_missing(void) {
    NxgluePort p = tp_port();
    char buf[PATH_MAX];
    ARGV("--dump");
    NxgluePortArgs a;
    nxglue_port_parse_args(&p, argc, argv, &a, buf, sizeof buf);
    CHECK(!a.dump);
    CHECK_STR(a.root, "extracted");
}

// row 30: the launcher flags, the same for every port
static void t_args_launcher_flags(void) {
    NxgluePort p = tp_port();
    char buf[PATH_MAX], want[PATH_MAX];
    NxgluePortArgs a;
    char *argv0[] = {"exe"};
    nxglue_port_parse_args(&p, 1, argv0, &a, buf, sizeof buf);
    CHECK(a.fullscreen == -1 && !a.build_only && !a.help);
    ARGV("--fullscreen", "--build-only", "--windowed", "-h");
    nxglue_port_parse_args(&p, argc, argv, &a, buf, sizeof buf);
    CHECK(a.fullscreen == 0);   // (the last one wins)
    CHECK(a.build_only && a.help);
    char *argv2[] = {"exe", "--windowed", "--fullscreen", "--help"};
    nxglue_port_parse_args(&p, 4, argv2, &a, buf, sizeof buf);
    CHECK(a.fullscreen == 1 && a.help);
    CHECK(realpath(th_tmpdir(), want));
    char *argv3[] = {"exe", "--build-dir", (char *)th_tmpdir()};
    nxglue_port_parse_args(&p, 3, argv3, &a, buf, sizeof buf);
    CHECK_STR(a.root, want);          // --build-dir: the game folder, resolved like the positional one
    char *argv4[] = {"exe", "--build-dir"};
    nxglue_port_parse_args(&p, 2, argv4, &a, buf, sizeof buf);
    CHECK_STR(a.root, "extracted");   // (no value: ignored)
    CHECK(strstr(nxglue_port_usage, "--build-only") && strstr(nxglue_port_usage, "--data-root") && strstr(nxglue_port_usage, "--windowed"));
}

static const th_case cases[] = {
    TH_CASE(t_args_launcher_flags, "CONTRACTS core/port 4 (row 30 launcher flags)"),
    TH_CASE(t_args_default_root, "CONTRACTS core/port 3"), TH_CASE(t_args_options, "CONTRACTS core/port 3 (D6)"),
    TH_CASE(t_args_positional_root, "CONTRACTS core/port 3"), TH_CASE(t_args_trailing_value_missing, "CONTRACTS core/port 3"),
};
TH_MAIN(cases)
