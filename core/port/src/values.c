// core/port: the game values table (NxgluePort.values, CONTRACTS core/port 6.6; SHAPE game-values). The port's
// hand-written table in the core/rt cheats format (nxglue_cheats.h, CONTRACTS core/rt 13) goes into core/rt's engine:
// parsed at settings init (the main is not loaded yet, so the build-ID gate is shut and the address rows show locked),
// its list in the core/port/config aggregator (ini section [cheats] or the table's `#section`; menu pages by row), the
// same text parsed again at kernel ready with the main's build ID and base (the engine keeps the rows, the list and the
// stored values and evaluates the gate again), and the write rows on the library game tick before the port's own.
// Only the aggregator (cfg_*) and the engine are used here, so t_port_values tests it without a window, a GPU or a game.
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <string.h>

#include "config.h"          // core/port/config: cfg_add_list, cfg_bind_library
#include "nxglue_cheats.h"   // core/rt: the engine
#include "port_int.h"

#define LOG(...) fprintf(stderr, __VA_ARGS__)

_Static_assert(NXGLUE_PORT_VALUES_MAX_BYTES == NXRT_CHEATS_MAX_BYTES, "derive.c's table size check = the engine's limit");

static const NxgluePortValues *g_v;   // the running port's field (NULL: no table loaded)
static NxrtCheatPort g_cp;
static uint8_t g_build[8];
static const char k_name[] = "values.tsv";   // (the log name: the port's runtime/values.tsv)

static NxrtCheatPort cheat_port(const NxgluePortValues *v) {
    return (NxrtCheatPort){.size = sizeof(NxrtCheatPort), .ctx = v->ctx, .anchor = v->anchor, .value = v->value,
                           .apply = v->apply, .in_play = v->in_play};
}

int nxglue_port__values_add(const NxgluePort *p) {
    g_v = NULL;
    const NxgluePortValues *v = nxglue_port__values(p);
    if (!v) return 0;
    g_cp = cheat_port(v);   // (no build ID, no main base: the address rows stay locked until kernel ready)
    int32_t rc = nxrt_cheats_parse(v->table, strlen(v->table), &g_cp, k_name);
    if (rc == NXRT_CHEATS_NONE) return 0;
    if (rc != NXRT_CHEATS_OK) { LOG("[values] the port's table was refused (%d): no game values\n", (int)rc); return -1; }
    const SetdescList *l = nxrt_cheats_list();
    if (!l || cfg_add_list(l, 0) != 0) {
        LOG("[values] the settings layer refused the [%s] rows: no game values\n", l ? l->section : "?");
        nxrt_cheats_unload();
        return -1;
    }
    g_v = v;
    return 0;
}

void nxglue_port__values_bind(void) {
    if (!g_v) return;
    if (!cfg_bind_library(nxrt_cheats_list())) LOG("[values] the [%s] rows not aggregated\n", nxrt_cheats_list()->section);
}

void nxglue_port__values_boot(const uint8_t *build_id, uint32_t build_id_len, uint64_t main_base) {
    if (!g_v) return;
    NxrtCheatPort cp = cheat_port(g_v);
    if (build_id && build_id_len) {
        uint32_t n = build_id_len < sizeof g_build ? build_id_len : (uint32_t)sizeof g_build;
        memcpy(g_build, build_id, n);
        cp.build_id = g_build, cp.build_id_len = n;
    }
    cp.main_base = main_base;
    g_cp = cp;
    int32_t rc = nxrt_cheats_parse(g_v->table, strlen(g_v->table), &g_cp, k_name);   // (the same text: rows and values stay)
    if (rc != NXRT_CHEATS_OK) { LOG("[values] the table at kernel ready: %d (off)\n", (int)rc); g_v = NULL; }
    else if (nxrt_cheats_note()[0]) LOG("[values] %s\n", nxrt_cheats_note());
}

bool nxglue_port__values_on(void) { return g_v != NULL; }
void nxglue_port__values_tick(void) { if (g_v) nxrt_cheats_tick(); }
// NxgluePort.text_driver (CONTRACTS core/port 6.7): the driver lives in the port's link (link->text_install); its mode
// is the `text_speed` row. No row: not installed. Not installed for another reason (A32, not found in this main): the
// row is locked with a note on it. The debug knob <P>_TEXT_LOG (1: one line per page crawl, 2: + each controller).
static const char k_text_locked[] = "Text speed: this game build's text crawl was not found";
uint32_t nxglue_port__text_boot(const NxgluePort *p, const NxgluePortLink *link) {
    if (!p || !NXGLUE_PORT_HAS(p, text_layout) || !p->text_driver) return 0;
    int32_t h = g_v ? nxrt_cheat_handle("text_speed") : -1;
    if (h < 0) { LOG("[text] text_driver %u: the values table has no text_speed row: not installed\n", p->text_driver); return 0; }
    if (!link || !link->text_install) {   // (the link is always the full size: derive.c)
        LOG("[text] text_driver %u: no driver in this port's link (A64 only): text speed off\n", p->text_driver);
        nxrt_cheat_lock(h, k_text_locked);
        return 0;
    }
    const char *e = nxglue_port_env("TEXT_LOG");
    int log = e && *e >= '0' && *e <= '9' ? *e - '0' : 0;
    uint32_t n = link->text_install(p->text_driver, p->text_layout, h, log);
    if (!n) nxrt_cheat_lock(h, k_text_locked);
    return n;
}
void nxglue_port__values_reset_for_tests(void) { g_v = NULL; nxrt_cheats_unload(); }
