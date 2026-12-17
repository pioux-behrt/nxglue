// core/port tests: a fake port (the values of a 64-bit, 5-argument port with main and sdk), its settings and hooks
// recording into a letter log, and a link table whose entries do nothing. SPDX-License-Identifier: MIT
#pragma once
#include "th.h"   // (first: it sets _GNU_SOURCE)
#include <string.h>
#include "port_int.h"

static char tp_log[256];
static size_t tp_n;
__attribute__((unused)) static void tp_rec(char c) { if (tp_n + 1 < sizeof tp_log) tp_log[tp_n++] = c, tp_log[tp_n] = 0; }
static void tp_init(int argc, char **argv) { (void)argc, (void)argv; tp_rec('I'); }
static void tp_load(void) { tp_rec('L'); }
static void tp_save(void) { tp_rec('S'); }
static const char *tp_env_value;   // what the settings layer answers for every suffix (NULL: unset)
static const char *tp_env(const char *suffix) { (void)suffix; return tp_env_value; }
static void tp_void(void) {}
__attribute__((unused)) static const NxgluePortSettings tp_settings = {.init = tp_init, .load = tp_load, .save = tp_save, .env = tp_env};
__attribute__((unused)) static struct GfxhostInstance *tp_default_inst(void) { return NULL; }
static const NxrtBuildId tp_builds[] = {
    {{0x9f, 0x22, 0x1e, 0x1a, 0xfa, 0x65, 0xba, 0x54}, "1.1.0", 0, 2},
    {{0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08}, "1.2.0", NXRT_BUILD_DEV, 3},
};
static const NxrtModuleSpec tp_modules[] = {{"main", 0x7000000000ull, 0, 0}, {"sdk", 0x7004000000ull, 0, 0}};
static NxgluePort tp_port(void) {
    NxgluePort p = {
        .size = sizeof(NxgluePort), .abi = NXGLUE_ABI,
        .names = {.env_prefix = "TPORT", .app_name = "tport-recomp", .exe_label = "Tport", .data_dir_name = "tport-recomp",
                  .log_name = "Tport.log", .bundle_id = "io.example.tport"},
        .rt = {.size = sizeof(NxrtGame), .abi = NXGLUE_ABI, .title_id = 0x0100ABCD00005000ull, .builds = tp_builds,
               .nbuilds = 2, .guest_bits = 64, .layout = NXRT_LAYOUT_A64, .modules = tp_modules, .nmodules = 2,
               .entry_nargs = 5, .flags = NXRT_F_CORE_GATES},
        .audren_work_buffer = 0x200000,
        .setup = {.romfs_marker = "region_common"},
    };
    return p;
}
static const NxrtCpuOps tp_cpu;
static uint64_t tp_sym(const char *n) { (void)n; return 0; }
static void tp_args(uint32_t h, uint32_t n, uint64_t a[5]) { (void)h, (void)n, (void)a; }
static const char *tp_root(void) { return "/tmp"; }
static bool tp_res(const char *n, const char *d, char *o, size_t c) { (void)n, (void)d, (void)o, (void)c; return false; }
__attribute__((unused)) static NxgluePortLink tp_link(void) {
    NxgluePortLink l = {.size = sizeof l, .abi = NXGLUE_ABI, .cpu = &tp_cpu, .host_symbol = tp_sym, .stub_symbol = tp_sym,
                        .entry_args = tp_args, .dispatch_init = tp_void, .fatal_trace = tp_void, .paths_init = tp_void,
                        .data_root = tp_root, .resource = tp_res, .gfxhost_default = tp_default_inst};
    return l;
}
