// core/port: the struct checks and the facts derived from the profile (no I/O, no other library). SPDX-License-Identifier: MIT
#include <stdlib.h>
#include <string.h>

#include "port_int.h"
#include "config.h"   // (settings_desc.h items and CFG_MAX_ITEMS; header only, no aggregator call)

int nxglue_port_check(const NxgluePort *p, const NxgluePortLink *link, char *why, size_t n) {
#define BAD(...) do { snprintf(why, n, __VA_ARGS__); return 1; } while (0)
    if (!p) BAD("no port struct");
    // the one library version check (S2L F2): NXGLUE_ABI covers core, core/rt, core/port and the modules
    if (!NXGLUE_ABI_OK(p->abi))
        BAD("NXGLUE_ABI %u: this library is NXGLUE_ABI %d (rebuild the port against this SDK)", p->abi, NXGLUE_ABI);
    // NXGLUE_ABI 2's first layout ends with hooks; a field after it reads as 0 / NULL in a shorter struct
    if (!NXGLUE_PORT_HAS(p, hooks)) BAD("NxgluePort size %u: shorter than NXGLUE_ABI 2's first layout (%zu)", p->size, offsetof(NxgluePort, hooks) + sizeof p->hooks);
    if (!link || link->size < sizeof(NxgluePortLink) || !NXGLUE_ABI_OK(link->abi))
        BAD("the instantiation header does not match this library (link size %u abi %u)", link ? link->size : 0u, link ? link->abi : 0u);
    if (p->rt.size < sizeof(NxrtGame) || !NXGLUE_ABI_OK(p->rt.abi))
        BAD("the profile (.rt) is not NXGLUE_ABI %d", NXGLUE_ABI);
    const NxgluePortNames *nm = &p->names;
    if (!nm->env_prefix || !*nm->env_prefix || !nm->app_name || !nm->exe_label || !nm->data_dir_name || !nm->log_name)
        BAD("names: env_prefix, app_name, exe_label, data_dir_name and log_name are required");
    if (p->rt.nbuilds > NXGLUE_PORT_MAX_BUILDS) BAD("more than %d build rows", NXGLUE_PORT_MAX_BUILDS);
    if (nxglue_port__table_check(p, why, n)) return 1;
    if (!link->gfxhost_default) BAD("the instantiation header has no default host table (rebuild against this SDK)");
    if (!link->cpu || !link->host_symbol || !link->stub_symbol || !link->entry_args || !link->dispatch_init ||
        !link->fatal_trace)
        BAD("the instantiation header left a link entry empty");
    if (!!link->paths_init + !!link->data_root + !!link->resource == 1 || (link->paths_init && (!link->data_root || !link->resource)))
        BAD("paths: rt_paths_init, rt_data_root and rt_resource are all the port's or all NULL (sys-host paths)");
    return 0;
#undef BAD
}

// NxgluePort.gfx / .warp (CONTRACTS core/port 6.3, 6.4): values the entry would hand on with no meaning
int nxglue_port__table_check(const NxgluePort *p, char *why, size_t n) {
#define BAD(...) do { snprintf(why, n, __VA_ARGS__); return 1; } while (0)
    if (!p) return 0;
    if (NXGLUE_PORT_HAS(p, gfx)) {
        const NxgluePortGfx *g = &p->gfx;
        if (g->timing_class > NXGLUE_PORT_TIMING_LAST) BAD("gfx: timing_class %u is not a GFXHOST_TIMING_* value", g->timing_class);
        if (g->frame_rate_flags & ~NXGLUE_PORT_FR_KNOWN) BAD("gfx: frame_rate_flags 0x%x: unknown GFXHOST_FR_* bits", g->frame_rate_flags);
        if (g->drs_lever_flags & ~NXGLUE_PORT_DRS_KNOWN)
            BAD("gfx: drs_lever_flags 0x%x: unknown GFXHOST_GAME_DRS_LEVER_* bits", g->drs_lever_flags);
        if ((g->drs_lever_flags || g->drs_ctx) && !g->drs_apply && !(g->drs_lever_flags & (NXGLUE_PORT_DRS_GPU_TIMER | NXGLUE_PORT_DRS_FROZEN)))
            BAD("gfx: a DRS lever without GPU_TIMER or GPU_FROZEN needs drs_apply (the game's own scale pin)");
        if ((g->drs_lever_flags & NXGLUE_PORT_DRS_GPU_TIMER) && (g->drs_lever_flags & NXGLUE_PORT_DRS_FROZEN))
            BAD("gfx: drs_lever_flags: GPU_TIMER and GPU_FROZEN are exclusive");
    }
    if (NXGLUE_PORT_HAS(p, warp)) {
        const NxgluePortWarp *w = &p->warp;
        if (w->nunlocks > NXGLUE_PORT_WARP_MAX_UNLOCKS) BAD("warp: %u unlocks, at most %d", w->nunlocks, NXGLUE_PORT_WARP_MAX_UNLOCKS);
        if (!w->unlocks != !w->nunlocks) BAD("warp: unlocks and nunlocks are both set or both 0 / NULL");
        if (w->reserved) BAD("warp: reserved is 0");
        if (!w->backend && (w->unlocks || w->arrive_hold || w->arrive_timeout || w->files))
            BAD("warp: unlocks / arrive values / files without a backend");
    }
    if (NXGLUE_PORT_HAS(p, kernel) && p->kernel) {   // (CONTRACTS 6.8; nxrt_personality_set checks the same at run time)
        const NxrtPersonality *k = p->kernel;
        if (k->size < 8 || !NXGLUE_ABI_OK(k->abi)) BAD("kernel: size / abi (NXGLUE_ABI %d)", NXGLUE_ABI);
        if (k->nfns > 256 || (k->nfns && !k->fns)) BAD("kernel: %u SVCs (at most 256, with a table)", k->nfns);
        if (k->gate_cores > 8) BAD("kernel: %u core gates (at most 8)", k->gate_cores);
    }
    if (nxglue_port__values_check(p, why, n)) return 1;
    return nxglue_port__text_check(p, why, n);
#undef BAD
}
// NxgluePort.values (CONTRACTS core/port 6.6): the field's own checks; the table text is checked by its parse (one log
// line naming line and column, the table is then off)
const NxgluePortValues *nxglue_port__values(const NxgluePort *p) {
    return p && NXGLUE_PORT_HAS(p, values) && p->values.table ? &p->values : NULL;
}
int nxglue_port__values_check(const NxgluePort *p, char *why, size_t n) {
    if (!p || !NXGLUE_PORT_HAS(p, values)) return 0;
    const NxgluePortValues *v = &p->values;
    if (!v->table) {
        if (v->ctx || v->anchor || v->value || v->apply || v->in_play) { snprintf(why, n, "values: ctx / callbacks without a table"); return 1; }
        return 0;
    }
    if (!*v->table) { snprintf(why, n, "values: an empty table (NULL for none)"); return 1; }
    if (strnlen(v->table, NXGLUE_PORT_VALUES_MAX_BYTES + 1) > NXGLUE_PORT_VALUES_MAX_BYTES) {
        snprintf(why, n, "values: the table is over %u bytes", NXGLUE_PORT_VALUES_MAX_BYTES);
        return 1;
    }
    return 0;
}
// NxgluePort.text_driver / text_layout (CONTRACTS core/port 6.7): a known driver; a layout only with a driver; a driver
// needs the values table (its mode is the table's `text_speed` row)
int nxglue_port__text_check(const NxgluePort *p, char *why, size_t n) {
    if (!p || !NXGLUE_PORT_HAS(p, text_layout)) return 0;
    if (p->text_driver > NXGLUE_TEXT_LETTER_ANIM) { snprintf(why, n, "text_driver: unknown driver %u", p->text_driver); return 1; }
    if (!p->text_driver && p->text_layout) { snprintf(why, n, "text_layout without a text_driver"); return 1; }
    if (p->text_driver && !nxglue_port__values(p)) { snprintf(why, n, "text_driver: needs the values table (its text_speed row)"); return 1; }
    return 0;
}
// a NxgluePortWarpFile path: relative, '/'-separated, no empty / "." / ".." part, no '\\' or ':', under 512 bytes
bool nxglue_port_warp_path_ok(const char *path) {
    if (!path || !*path || *path == '/' || strlen(path) >= 512 || strpbrk(path, "\\:")) return false;
    for (const char *p = path; *p;) {
        size_t n = strcspn(p, "/");
        if (n == 0 || (n == 1 && p[0] == '.') || (n == 2 && p[0] == '.' && p[1] == '.')) return false;
        p += n;
        if (*p == '/' && !*++p) return false;   // (a trailing '/': a folder, not a file)
    }
    return true;
}
// "<env_prefix lowercased>_lever" (the gfx lever's log name)
const char *nxglue_port_lever_name(const NxgluePort *p, char *buf, size_t n) {
    const char *pre = p && p->names.env_prefix ? p->names.env_prefix : "nxglue";
    size_t i = 0;
    for (; pre[i] && i + 7 < n; i++) buf[i] = (char)((pre[i] >= 'A' && pre[i] <= 'Z') ? pre[i] - 'A' + 'a' : pre[i]);
    snprintf(buf + i, n - i, "_lever");
    return buf;
}
// NxgluePort.on_game_tick: a present since the last tick (never before the first; a counter that restarted counts)
bool nxglue_port_tick_due(uint64_t frame, uint64_t last) { return frame != 0 && frame != last; }

static bool has_module(const NxgluePort *p, const char *name) {
    for (uint32_t i = 0; i < p->rt.nmodules; i++)
        if (p->rt.modules[i].name && !strcmp(p->rt.modules[i].name, name)) return true;
    return false;
}

// every port's order of 11-22 (proposal 1b): 4 args and 5 args 32-bit: sdk at x2; 5 args 64-bit: everything at x3
void nxglue_port_rtld_plan(const NxgluePort *p, uint32_t nargs, NxgluePortRtldPlan *out) {
    memset(out, 0, sizeof *out);
    const bool late = nargs >= 5 && p->rt.guest_bits != 32;   // 5 args 64-bit: sdk in x3; else sdk in x2
    const bool sdk = has_module(p, "sdk"), main_ = has_module(p, "main");
    if (!late) {
        if (sdk) out->x2[out->n2++] = "sdk";
    } else if (sdk) out->x3[out->n3++] = "sdk";
    for (uint32_t i = 0; i < p->rt.nmodules && out->n3 < NXRT_MAX_MODULES; i++) {   // the others, in the profile's order
        const char *m = p->rt.modules[i].name;
        if (m && strcmp(m, "sdk") && strcmp(m, "main")) out->x3[out->n3++] = m;
    }
    if (main_ && out->n3 < NXRT_MAX_MODULES) out->x3[out->n3++] = "main";
    out->fini = nargs >= 5;
}

void nxglue_port_setup_facts(const NxgluePort *p, bool dev_versions, NxgluePortSetupFacts *out) {
    memset(out, 0, sizeof *out);
    snprintf(out->title_id, sizeof out->title_id, "%016llX", (unsigned long long)p->rt.title_id);
    for (uint32_t i = 0; i < p->rt.nbuilds && out->n_builds < NXGLUE_PORT_MAX_BUILDS; i++) {
        const NxrtBuildId *b = &p->rt.builds[i];
        if ((b->flags & NXRT_BUILD_DEV) && !dev_versions) continue;
        memcpy(out->build_ids[out->n_builds], b->id, 8);
        out->versions[out->n_builds++] = b->version;
    }
    uint32_t np = 0;
    for (uint32_t i = 0; i < p->rt.nmodules && np < NXRT_MAX_MODULES; i++) {
        const NxrtModuleSpec *m = &p->rt.modules[i];
        if (!m->name || !strcmp(m->name, "main")) continue;
        if (m->flags & (NXRT_MODSPEC_OPTIONAL | NXRT_MODSPEC_ONLY_IF_LIFTED)) continue;
        out->parts[np++] = m->name;
    }
    out->parts[np] = NULL;
}

const char nxglue_port_mods_note_default[] =
    "Mods are on. If this started with a new mod, move it out of the mods folder: mods made for a later version of "
    "the game can crash this one.";
const char *nxglue_port_mods_note(const NxgluePort *p) { return p->mods_note ? p->mods_note : nxglue_port_mods_note_default; }

uint64_t nxglue_port_work_buffer(const NxgluePort *p, const char *knob) {
    if (knob && *knob) {
        char *end = NULL;
        unsigned long long v = strtoull(knob, &end, 0);
        if (end && end != knob && !*end && v > 0) return (uint64_t)v;
    }
    return p->audren_work_buffer;
}

// ---- r2 defaults: the facts the library defaults derive (no I/O; defaults.c applies them)
// the default ini: the env prefix lowercased + ".ini" ("CATCH" -> catch.ini)
const char *nxglue_port_default_ini_name(const NxgluePort *p, char *buf, size_t n) {
    const char *pre = p && p->names.env_prefix ? p->names.env_prefix : "nxglue";
    size_t i = 0;
    for (; pre[i] && i + 5 < n; i++) buf[i] = (char)((pre[i] >= 'A' && pre[i] <= 'Z') ? pre[i] - 'A' + 'a' : pre[i]);
    snprintf(buf + i, n - i, ".ini");
    return buf;
}
// gfx-host's port-origin defaults: the library's, then the port's (NxgluePortLink.nvn_defaults); a later entry of
// the same key replaces an earlier one. Entries without '=', outside GFXHOST_ / NXGLUE_ or with a key of 64 bytes or
// more are skipped and counted in *bad, and so are entries past cap.
static uint32_t nvn_defaults_add(const char *const *list, char (*keys)[64], const char **vals, uint32_t n, uint32_t cap,
                                 uint32_t *bad) {
    for (; list && *list; list++) {
        const char *e = *list, *eq = strchr(e, '=');
        size_t kl = eq ? (size_t)(eq - e) : 0;
        char k[64];
        int lib = kl > 8 && !strncmp(e, "GFXHOST_", 8), nx = kl > 7 && !strncmp(e, "NXGLUE_", 7);
        if (!eq || kl >= 64 || (!lib && !nx)) { (*bad)++; continue; }
        memcpy(k, e, kl), k[kl] = 0;
        uint32_t i = 0;
        while (i < n && !(strlen(keys[i]) == kl && !strncmp(keys[i], k, kl))) i++;
        if (i == n) {
            if (n == cap) { (*bad)++; continue; }
            memcpy(keys[i], k, kl + 1), n++;
        }
        vals[i] = eq + 1;
    }
    return n;
}
uint32_t nxglue_port_nvn_defaults(const char *const *lib, const char *const *port, char (*keys)[64], const char **vals,
                                  uint32_t cap, uint32_t *bad) {
    *bad = 0;
    return nvn_defaults_add(port, keys, vals, nvn_defaults_add(lib, keys, vals, 0, cap, bad), cap, bad);
}
static bool knob_on(const char *v) { return v && *v && strcmp(v, "0") && strcmp(v, "off") && strcmp(v, "false") && strcmp(v, "no"); }
// NxgluePortInput: the knob, then a warp run (one of the warp knobs set)
int nxglue_port_no_user_input(const NxgluePort *p, const char *(*env)(const char *suffix)) {
    static const char *const def_warp[] = {"PLACE", "DOORJUMP_TEST", NULL};
    static const char *const def_warp_backend[] = {"PLACE", "DOORJUMP_TEST", "WARP", "ROUTE", NULL};   // (NxgluePort.warp)
    const char *nui = env("NXGLUE_DEBUG_SCRIPT:no_user_input");
    if (nui && *nui) return knob_on(nui) ? 1 : 0;
    const NxgluePortInput *in = p && NXGLUE_PORT_HAS(p, input) ? &p->input : NULL;
    const bool backend = p && NXGLUE_PORT_HAS(p, warp) && p->warp.backend;
    const char *const *w = in && in->warp_knobs ? in->warp_knobs : backend ? def_warp_backend : def_warp;
    for (uint32_t i = 0; w[i] && i < 32; i++) {
        const char *v = env(w[i]);
        if (v && *v) return 1;
    }
    return -1;
}
// the default window: <P>_WINDOW=WxH (else 1280 x 720), <P>_HIDDEN, scripted runs do not take the focus
// (NXGLUE_DEBUG_SCRIPT=no_user_input on, or unset with NXGLUE_DEBUG_SCRIPT=input / NXGLUE_DEBUG_SCRIPT=host_input set), fullscreen from the [video] row unless a size
// or hidden was asked for
void nxglue_port_default_window_cfg(const char *(*env)(const char *suffix), bool fullscreen, uint32_t *flags, int32_t *w, int32_t *h) {
    const char *size = env("WINDOW"), *hidden = env("HIDDEN"), *nui = env("NXGLUE_DEBUG_SCRIPT:no_user_input");
    int ww = 1280, hh = 720;
    if (size && sscanf(size, "%dx%d", &ww, &hh) != 2) ww = 1280, hh = 720;
    uint32_t f = 0;
    if (knob_on(hidden)) f |= NXGLUE_PORT_WIN_HIDDEN;
    (void)nui;
    const int rule = nxglue_port_no_user_input(nxglue_port_profile(), env);   // (the knob, a warp run)
    bool scripted = rule >= 0 ? rule == 1 : (env("NXGLUE_DEBUG_SCRIPT:input") != NULL || env("NXGLUE_DEBUG_SCRIPT:host_input") != NULL);
    if (scripted) f |= NXGLUE_PORT_WIN_NO_ACTIVATE;
    if (fullscreen && !size && !(f & NXGLUE_PORT_WIN_HIDDEN)) f |= NXGLUE_PORT_WIN_FULLSCREEN;
    *flags = f, *w = ww, *h = hh;
}
