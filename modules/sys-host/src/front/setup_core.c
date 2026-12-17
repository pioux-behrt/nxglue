// sys-host setup engine: check, the page state machine, the view, navigation, the test script (design section 4).
// Strings sit in this file per page (English for the pilot; one place for later translation).
// SPDX-License-Identifier: MIT
#if !defined(_GNU_SOURCE)
#  define _GNU_SOURCE 1
#endif
#include "setup_int.h"
#include "syshost_gamedata.h"
#include "nxglue_debug.h"

#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

void su_log(SyshostSetup *s, const char *fmt, ...) {
    char b[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if (s && s->cfg.log) s->cfg.log(s->cfg.user, b);
    else fprintf(stderr, "%s\n", b);
}
static int is_file(const char *p) { struct stat st; return stat(p, &st) == 0 && S_ISREG(st.st_mode); }

static int port_ok(const SyshostSetupPort *p) {
    return p && p->size >= offsetof(SyshostSetupPort, ctx) + sizeof(void *) && p->data_dir && p->lib_path &&
           p->n_phases <= SU_MAX_PHASES && (p->n_phases == 0 || p->phases);
}
uint32_t syshost_setup_update_policy(const SyshostSetupPort *port) {
    return port && (port->flags & SYSHOST_SETUP_F_UPDATE_ASK) ? SYSHOST_SETUP_UPDATE_ASK : SYSHOST_SETUP_UPDATE_REBUILD;
}

// ---- evaluation: shared by check and open
typedef struct Eval {
    uint32_t state, todo_mask;
    int todo[SU_MAX_PHASES], n_todo;
    char lib[SU_PATH], why[160];
    uint32_t permille;
} Eval;
static void evaluate(const SyshostSetupPort *p, const char *setup_dir, SuJournal *j, int have_journal, Eval *e) {
    memset(e, 0, sizeof *e);
    if (!have_journal || !j->dump[0]) { e->state = SYSHOST_SETUP_NEED_SETUP; snprintf(e->why, sizeof e->why, "no game files chosen yet"); return; }
    su_recover_publish(setup_dir, j, p->lib_id);
    char gw[600];   // (a game file through a plug-in: its code files to exefs/ first, design s6)
    if (syshost_gamedata_exefs(j->dump, NULL, gw, sizeof gw) < 0) fprintf(stderr, "gamedata: %s\n", gw);
    char m[SU_PATH + 16];
    snprintf(m, sizeof m, "%s/exefs/main", j->dump);
    if (!is_file(m)) { e->state = SYSHOST_SETUP_DUMP_GONE; snprintf(e->why, sizeof e->why, "the game files are not at %.120s", j->dump); return; }
    // the light check: the version may have changed under the same path (the player replaced the files)
    SyshostDumpExpect x = p->expect;
    x.measure_dir = 0;
    SyshostDumpReport r = {.size = sizeof r};
    uint32_t pr = syshost_dump_check(j->dump, &x, &r);
    if (pr & (SYSHOST_DUMP_TITLE | SYSHOST_DUMP_VERSION_BAD | SYSHOST_DUMP_NO_MAIN | SYSHOST_DUMP_EXEFS_PART | SYSHOST_DUMP_NO_ROMFS)) {
        e->state = SYSHOST_SETUP_DUMP_GONE;
        snprintf(e->why, sizeof e->why, "the files at %.100s no longer pass the check (0x%x)", j->dump, pr);
        return;
    }
    if (!j->have_build_id || memcmp(j->build_id, r.build_id, 8)) { memcpy(j->build_id, r.build_id, 8); j->have_build_id = 1; }
    su_lib_for(p, j->build_id, e->lib, sizeof e->lib);
    int code_only = 1, code_stale_id = 0;
    uint64_t wsum = 0, wdone = 0;
    for (uint32_t i = 0; i < p->n_phases; i++) {
        if (!su_phase_needed(p, i)) continue;
        const SyshostSetupPhase *ph = &p->phases[i];
        int todo;
        char jn[56];
        SuJPhase *q = su_journal_phase(j, su_jname(p, i, j->build_id, jn, sizeof jn), 0);
        if (ph->flags & SYSHOST_SETUP_PH_CODE) {
            todo = !su_lib_ready(e->lib, p->lib_id);
            char id[128];
            if (todo && su_read_id(e->lib, id, sizeof id) == 0 && p->lib_id && strcmp(id, p->lib_id)) code_stale_id = 1;
        } else {
            todo = !q || q->state != SU_PH_DONE || q->key != su_phase_key(p, i, j->build_id);
            if (todo) code_only = 0;
        }
        if (todo) { e->todo[e->n_todo++] = (int)i; e->todo_mask |= 1u << i; }
        if (q && q->total) { wsum += 1000; wdone += q->state == SU_PH_DONE ? 1000 : 1000 * q->done / q->total; }
        else wsum += 1000, wdone += todo ? 0 : 1000;
    }
    e->permille = wsum ? (uint32_t)(wdone * 1000 / wsum) : 0;
    if (!e->n_todo) { e->state = SYSHOST_SETUP_READY; snprintf(e->why, sizeof e->why, "ready"); return; }
    if (j->run == SU_RUN_ACTIVE) { e->state = SYSHOST_SETUP_RESUME; snprintf(e->why, sizeof e->why, "an interrupted setup at %u.%u %%", e->permille / 10, e->permille % 10); return; }
    if (code_only && code_stale_id && j->run != SU_RUN_FAILED) { e->state = SYSHOST_SETUP_UPDATE; snprintf(e->why, sizeof e->why, "the game code is for another app version"); return; }
    e->state = SYSHOST_SETUP_NEED_BUILD;
    snprintf(e->why, sizeof e->why, "%d step(s) to run%s%.100s", e->n_todo, j->fail[0] ? "; last build failed: " : "", j->fail);
}
static void setup_dir_of(const SyshostSetupPort *p, char *out, size_t n) { snprintf(out, n, "%s/setup", p->data_dir); }

int syshost_setup_check(const SyshostSetupPort *p, SyshostSetupReport *r) {
    if (!port_ok(p) || !r || r->size < offsetof(SyshostSetupReport, lib)) return SYSHOST_SETUP_E_INVALID;
    uint32_t keep = r->size < sizeof *r ? r->size : (uint32_t)sizeof *r;
    SyshostSetupReport o;
    memset(&o, 0, sizeof o);
    o.size = keep;
    char dir[SU_PATH];
    setup_dir_of(p, dir, sizeof dir);
    SuJournal j;
    int have = su_journal_read(dir, &j) == 0;
    // another engine holds the lock: it may be mid-build (only when there is a journal: a first launch has no lock)
    if (have) {
        int fd = su_lock(dir);
        if (fd < 0) { o.state = SYSHOST_SETUP_BUSY; snprintf(o.why, sizeof o.why, "setup is running in another window"); memcpy(r, &o, keep); return 0; }
        su_unlock(fd);
    }
    Eval e;
    evaluate(p, dir, &j, have, &e);
    o.state = e.state, o.phases_todo = e.todo_mask, o.permille_done = e.permille;
    snprintf(o.dump_dir, sizeof o.dump_dir, "%s", have ? j.dump : "");
    snprintf(o.why, sizeof o.why, "%s", e.why);
    snprintf(o.lib, sizeof o.lib, "%s", e.lib[0] ? e.lib : p->lib_path);
    memcpy(o.build_id, j.build_id, 8);
    memcpy(r, &o, keep);
    return 0;
}

// ---- rows of the current page
enum { A_NONE, A_FIND, A_CHOOSE, A_OPTIONS, A_DETAILS, A_QUIT, A_HIT, A_BACK, A_START, A_CANCEL, A_KEEP, A_STOP, A_RETRY,
       A_CONTINUE, A_USE_DIR, A_UP_DIR, A_ENTER, A_ROOT, A_OPT, A_REBUILD, A_STOP_SCAN, A_LATER, A_COPYMODE, A_SKIP };
typedef struct Row { char text[SYSHOST_SETUP_TEXT], value[48], help[SYSHOST_SETUP_TEXT]; uint32_t icon, flags; int act, idx; } Row;
#define MAXROWS 4096
static int addrow(Row *R, int n, int act, int idx, uint32_t icon, const char *fmt, ...) __attribute__((format(printf, 6, 7)));
static int addrow(Row *R, int n, int act, int idx, uint32_t icon, const char *fmt, ...) {
    if (n >= MAXROWS) return n;
    memset(&R[n], 0, sizeof R[n]);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(R[n].text, sizeof R[n].text, fmt, ap);
    va_end(ap);
    R[n].act = act, R[n].idx = idx, R[n].icon = icon;
    return n + 1;
}
static const char *page_name(uint32_t pg) {
    static const char *const n[] = {"?", "welcome", "scanning", "found", "pick", "problem", "options", "review", "building",
                                    "cancel", "resume", "failed", "done", "details", "update", "busy"};
    return pg < sizeof n / sizeof *n ? n[pg] : "?";
}
// Terse / verbose (owner 11-20, burndown row 93): these pages draw their verbose view in place (s->verbose); every other
// page reaches the details page with the same key.
static int has_verbose(uint32_t pg) {
    return pg == SYSHOST_SETUP_PG_REVIEW || pg == SYSHOST_SETUP_PG_BUILDING || pg == SYSHOST_SETUP_PG_CANCEL ||
           pg == SYSHOST_SETUP_PG_FAILED || pg == SYSHOST_SETUP_PG_PROBLEM;
}
static void opt_value(const SuOpt *o, char *out, size_t n) {
    const SetdescItem *it = o->it;
    if (it->type == SETDESC_BOOL) { snprintf(out, n, "%s", o->v ? "On" : "Off"); return; }
    if (it->type == SETDESC_ENUM) {
        for (uint32_t c = 0; c < it->choice_count; c++) if (it->choices[c].value == o->v) { snprintf(out, n, "%s", it->choices[c].label); return; }
    }
    snprintf(out, n, "%d%s", o->v, it->unit ? it->unit : "");
}
static int build_rows(SyshostSetup *s, Row *R) {
    int n = 0;
    switch (s->page) {
    case SYSHOST_SETUP_PG_WELCOME:
        n = addrow(R, n, A_FIND, 0, SYSHOST_SETUP_ICON_ACTION, "Find my game files");
        n = addrow(R, n, A_CHOOSE, 0, SYSHOST_SETUP_ICON_ACTION, "Choose a folder");
        if (s->n_opt) n = addrow(R, n, A_OPTIONS, 0, SYSHOST_SETUP_ICON_ACTION, "Options");
        n = addrow(R, n, A_DETAILS, 0, SYSHOST_SETUP_ICON_ACTION, "Details");
        n = addrow(R, n, A_QUIT, 0, SYSHOST_SETUP_ICON_ACTION, "Quit");
        break;
    case SYSHOST_SETUP_PG_SCANNING:
        n = addrow(R, n, A_STOP_SCAN, 0, SYSHOST_SETUP_ICON_ACTION, "Stop searching");
        break;
    case SYSHOST_SETUP_PG_FOUND:
        pthread_mutex_lock(&s->scan_mu);
        for (int i = 0; i < s->n_hits; i++) {
            int sup;
            const char *v = su_version_name(s->port, s->hit_bid[i], &sup);
            n = addrow(R, n, A_HIT, i, SYSHOST_SETUP_ICON_GAME, "Use %.60s%s%s%s", s->hits[i], v ? " (" : "", v ? v : "", v ? ")" : "");
            snprintf(R[n - 1].help, sizeof R[n - 1].help, "%s", s->hits[i]);
        }
        pthread_mutex_unlock(&s->scan_mu);
        n = addrow(R, n, A_CHOOSE, 0, SYSHOST_SETUP_ICON_ACTION, "Choose another folder");
        n = addrow(R, n, A_BACK, 0, SYSHOST_SETUP_ICON_ACTION, "Back");
        break;
    case SYSHOST_SETUP_PG_PICK:
        if (!s->cwd[0]) {
            for (int i = 0; i < s->n_roots; i++) {
                n = addrow(R, n, A_ROOT, i, SYSHOST_SETUP_ICON_DRIVE, "%s", s->roots[i].label);
                snprintf(R[n - 1].help, sizeof R[n - 1].help, "%s", s->roots[i].path);
            }
        } else {
            n = addrow(R, n, A_USE_DIR, 0, SYSHOST_SETUP_ICON_ACTION, "Use this folder");
            n = addrow(R, n, A_UP_DIR, 0, SYSHOST_SETUP_ICON_UP, "..");
            for (int i = 0; i < s->n_ent; i++) {
                n = addrow(R, n, A_ENTER, i, s->ent[i].game ? SYSHOST_SETUP_ICON_GAME : SYSHOST_SETUP_ICON_FOLDER, "%s", s->ent[i].name);
                snprintf(R[n - 1].help, sizeof R[n - 1].help, "%.60s/%.30s", s->cwd, s->ent[i].name);
            }
        }
        break;
    case SYSHOST_SETUP_PG_PROBLEM:
        if (s->problem == SYSHOST_SETUP_PR_DUMP_GONE) n = addrow(R, n, A_FIND, 0, SYSHOST_SETUP_ICON_ACTION, "Find them again");
        if (s->problem == SYSHOST_SETUP_PR_KEYS || (s->problem == SYSHOST_SETUP_PR_WRONG_VERSION && s->valid.file[0]))
            n = addrow(R, n, A_RETRY, 0, SYSHOST_SETUP_ICON_ACTION, "Try again");
        if (s->problem != SYSHOST_SETUP_PR_NO_SPACE && s->problem != SYSHOST_SETUP_PR_NO_BUILDER)
            n = addrow(R, n, A_CHOOSE, 0, SYSHOST_SETUP_ICON_ACTION, "Choose another folder");
        else n = addrow(R, n, A_RETRY, 0, SYSHOST_SETUP_ICON_ACTION, "Try again");
        n = addrow(R, n, A_DETAILS, 0, SYSHOST_SETUP_ICON_ACTION, s->verbose ? "Fewer details" : "Details");
        n = addrow(R, n, A_QUIT, 0, SYSHOST_SETUP_ICON_ACTION, "Quit");
        break;
    case SYSHOST_SETUP_PG_OPTIONS:
        for (int i = 0; i < s->n_opt; i++) {
            n = addrow(R, n, A_OPT, i, SYSHOST_SETUP_ICON_OPTION, "%s", s->opt[i].it->label);
            opt_value(&s->opt[i], R[n - 1].value, sizeof R[n - 1].value);
            snprintf(R[n - 1].help, sizeof R[n - 1].help, "%s", s->opt[i].it->help ? s->opt[i].it->help : "");
            if (s->opt[i].it->flags & SETDESC_F_REBUILD) R[n - 1].flags |= SYSHOST_SETUP_ROW_REBUILD;
        }
        n = addrow(R, n, A_CONTINUE, 0, SYSHOST_SETUP_ICON_ACTION, "Continue");
        break;
    case SYSHOST_SETUP_PG_REVIEW:
        n = addrow(R, n, A_START, 0, SYSHOST_SETUP_ICON_ACTION, "Start");
        if (su_pkg_is_file_install(s->dump)) {   // a game file: read it in place (default) or copy it as folders once
            n = addrow(R, n, A_COPYMODE, 0, SYSHOST_SETUP_ICON_OPTION, "Game data");
            snprintf(R[n - 1].value, sizeof R[n - 1].value, "%s", s->copy_folders ? "Copy as folders" : "Read from the game file");
            snprintf(R[n - 1].help, sizeof R[n - 1].help, "%s", s->copy_folders ? "Copies the game data once to this computer (uses disk, no keys needed later)"
                                                                               : "Reads the game file where it is (no copy; needs the file and its plug-in)");
        }
        if (s->n_opt) n = addrow(R, n, A_OPTIONS, 0, SYSHOST_SETUP_ICON_ACTION, "Options");
        n = addrow(R, n, A_CHOOSE, 0, SYSHOST_SETUP_ICON_ACTION, "Choose another folder");
        n = addrow(R, n, A_QUIT, 0, SYSHOST_SETUP_ICON_ACTION, "Quit");
        break;
    case SYSHOST_SETUP_PG_BUILDING:
        if (su_run_skippable(s)) n = addrow(R, n, A_SKIP, 0, SYSHOST_SETUP_ICON_ACTION, "Skip (finish while playing)");
        else if (atomic_load(&s->skip)) n = addrow(R, n, A_SKIP, 0, SYSHOST_SETUP_ICON_ACTION, "Skipping...");
        n = addrow(R, n, A_CANCEL, 0, SYSHOST_SETUP_ICON_ACTION, atomic_load(&s->cancel) ? "Stopping..." : "Cancel");
        break;
    case SYSHOST_SETUP_PG_CANCEL:
        n = addrow(R, n, A_KEEP, 0, SYSHOST_SETUP_ICON_ACTION, "Keep going");
        n = addrow(R, n, A_STOP, 0, SYSHOST_SETUP_ICON_ACTION, "Stop (finished work is kept)");
        break;
    case SYSHOST_SETUP_PG_RESUME:
        n = addrow(R, n, A_CONTINUE, 0, SYSHOST_SETUP_ICON_ACTION, "Continue");
        n = addrow(R, n, A_LATER, 0, SYSHOST_SETUP_ICON_ACTION, "Continue later (quit)");
        break;
    case SYSHOST_SETUP_PG_FAILED:
        n = addrow(R, n, A_RETRY, 0, SYSHOST_SETUP_ICON_ACTION, "Try again");
        if (s->n_opt && s->verbose) n = addrow(R, n, A_OPTIONS, 0, SYSHOST_SETUP_ICON_ACTION, "Change options");   // (terse: try again / quit)
        n = addrow(R, n, A_DETAILS, 0, SYSHOST_SETUP_ICON_ACTION, s->verbose ? "Fewer details" : "Details");
        n = addrow(R, n, A_QUIT, 0, SYSHOST_SETUP_ICON_ACTION, "Quit");
        break;
    case SYSHOST_SETUP_PG_DETAILS:
        n = addrow(R, n, A_BACK, 0, SYSHOST_SETUP_ICON_ACTION, "Back");
        break;
    case SYSHOST_SETUP_PG_UPDATE:
        n = addrow(R, n, A_REBUILD, 0, SYSHOST_SETUP_ICON_ACTION, "Rebuild now");
        n = addrow(R, n, A_QUIT, 0, SYSHOST_SETUP_ICON_ACTION, "Quit");
        break;
    case SYSHOST_SETUP_PG_BUSY:
        n = addrow(R, n, A_QUIT, 0, SYSHOST_SETUP_ICON_ACTION, "Quit");
        break;
    default: break;
    }
    return n;
}

// ---- page changes
static void go(SyshostSetup *s, uint32_t page) {
    if (page == SYSHOST_SETUP_PG_DETAILS && s->page != SYSHOST_SETUP_PG_DETAILS) s->prev_page = s->page, s->prev_problem = s->problem;
    s->page = page;
    s->cursor = 0;
    s->seq++;
    s->t_page = s->t_recheck = s->now;
}
static void problem(SyshostSetup *s, uint32_t pr, const char *path) {
    s->problem = pr;
    snprintf(s->problem_path, sizeof s->problem_path, "%s", path ? path : "");
    go(s, SYSHOST_SETUP_PG_PROBLEM);
}
// The details key (and the Details rows): verbose pages flip the view in place and keep it across page changes (the
// session's choice, never saved); other pages open the details page, and the key closes it again.
static void toggle_view(SyshostSetup *s) {
    if (s->page == SYSHOST_SETUP_PG_DETAILS) { s->page = s->prev_page, s->problem = s->prev_problem; s->seq++; s->cursor = 0; }
    else if (has_verbose(s->page)) { s->verbose = !s->verbose; s->seq++; }
    else go(s, SYSHOST_SETUP_PG_DETAILS);
    su_log(s, "[setup] view %s", s->page == SYSHOST_SETUP_PG_DETAILS ? "details" : s->verbose ? "verbose" : "terse");
}
static void load_opts(SyshostSetup *s) {
    const SyshostSetupPort *p = s->port;
    s->n_opt = 0;
    if (!p->lists) return;
    for (uint32_t l = 0; l < p->n_lists && s->n_opt < SU_MAX_OPTS; l++) {
        const SetdescList *L = p->lists[l];
        if (!L || L->version != NXGLUE_ABI) continue;
        for (uint32_t i = 0; i < L->count && s->n_opt < SU_MAX_OPTS; i++) {
            const SetdescItem *it = SETDESC_ITEM_AT(L, i);
            if (!(it->flags & SETDESC_F_SETUP) || !it->key || !it->label) continue;
            if (it->type != SETDESC_BOOL && it->type != SETDESC_ENUM && it->type != SETDESC_INT) continue;
            if (L->state) {
                SetdescState st = {.size = sizeof st, .available = 1};
                if (L->state(L->ctx, it->id, &st) == SETDESC_OK && !st.available) continue;   // feature absent: hidden
            }
            SuOpt *o = &s->opt[s->n_opt++];
            o->list = L, o->it = it, o->v = it->def;
            if (L->get) L->get(L->ctx, it->id, &o->v);
        }
    }
}
static void opt_step(SyshostSetup *s, int i, int dir) {
    SuOpt *o = &s->opt[i];
    const SetdescItem *it = o->it;
    int32_t v = o->v;
    if (it->type == SETDESC_BOOL) v = !v;
    else if (it->type == SETDESC_ENUM && it->choice_count) {
        uint32_t c = 0;
        while (c < it->choice_count && it->choices[c].value != v) c++;
        c = c >= it->choice_count ? 0 : (c + it->choice_count + (uint32_t)(dir < 0 ? -1 : 1)) % it->choice_count;
        v = it->choices[c].value;
    } else if (it->type == SETDESC_INT) {
        v += dir * (it->step ? it->step : 1);
        if (v < it->min) v = it->min;
        if (v > it->max) v = it->max;
    }
    if (o->list->set && o->list->set(o->list->ctx, it->id, v, SETDESC_ORIGIN_MENU) < 0) return;   // locked by env: unchanged
    o->v = v;
    s->seq++;
}
static int compute_todo(SyshostSetup *s) {
    Eval e;
    evaluate(s->port, s->setup_dir, &s->j, 1, &e);
    memcpy(s->todo, e.todo, sizeof s->todo);
    s->n_todo = e.n_todo;
    snprintf(s->lib, sizeof s->lib, "%s", e.lib[0] ? e.lib : s->port->lib_path);
    return (int)e.state;
}
static void use_dump(SyshostSetup *s, const SuValid *v) {
    snprintf(s->dump, sizeof s->dump, "%s", v->root);
    snprintf(s->j.dump, sizeof s->j.dump, "%s", v->root);
    memcpy(s->j.build_id, v->rep.build_id, 8);
    s->j.have_build_id = 1;
    if (s->j.run == SU_RUN_FAILED) s->j.run = SU_RUN_IDLE;
    su_journal_write(s->setup_dir, &s->j);
    if (s->cfg.dump_chosen) s->cfg.dump_chosen(s->cfg.user, v->root);
    su_log(s, "[setup] dump %s%s%s%s%s", v->root, v->file[0] ? " (game file " : "", v->file, v->file[0] ? ")" : "",
           v->file[0] && v->hint[0] ? " " : "");
    if (v->file[0] && v->hint[0]) su_log(s, "[setup] %s", v->hint);
    s->copy_folders = v->file[0] && !su_pkg_hw_aes();   // read in place by default; copy without AES instructions
    int st = compute_todo(s);
    if (st == SYSHOST_SETUP_READY) { go(s, SYSHOST_SETUP_PG_DONE); return; }
    go(s, s->n_opt ? SYSHOST_SETUP_PG_OPTIONS : SYSHOST_SETUP_PG_REVIEW);
}
static void validate_and_go(SyshostSetup *s, const char *path) {
    su_validate(s->port, path, &s->valid);
    if (s->valid.problem) { problem(s, s->valid.problem, path); return; }
    use_dump(s, &s->valid);
}
static void list_cwd(SyshostSetup *s) {
    free(s->ent);
    s->ent = NULL, s->n_ent = 0;
    if (!s->cwd[0]) { s->n_roots = su_roots(&s->cfg, s->port->data_dir, s->roots, SU_MAX_ROOTS); s->t_roots = s->now; return; }
    int n = su_list_dir(s->cwd, (int)s->show_hidden, &s->ent, &s->ent_err);
    s->n_ent = n > 0 ? n : 0;
}
static void enter_pick(SyshostSetup *s) { s->cwd[0] = 0; list_cwd(s); go(s, SYSHOST_SETUP_PG_PICK); }
static void up_dir(SyshostSetup *s) {
    for (int i = 0; i < s->n_roots; i++) if (!strcmp(s->cwd, s->roots[i].path)) { s->cwd[0] = 0; list_cwd(s); s->seq++; s->cursor = 0; return; }
    char *sl = strrchr(s->cwd, '/');
    if (!sl || sl == s->cwd) s->cwd[0] = 0;
    else *sl = 0;
    list_cwd(s);
    s->seq++;
    s->cursor = 0;
}

// Guards (device facts), then the worker
static void start_build(SyshostSetup *s) {
    const SyshostSetupPort *p = s->port;
    const SyshostSetupHints *h = p->hints;
    int copy = s->copy_folders && su_pkg_is_file_install(s->dump);
    if (compute_todo(s) == SYSHOST_SETUP_READY && !copy) { go(s, SYSHOST_SETUP_PG_DONE); return; }
    SuFacts f;
    su_facts(&s->cfg, p->data_dir, &f);
    for (int k = 0; k < s->n_todo; k++) {
        const SyshostSetupPhase *ph = &p->phases[s->todo[k]];
        char b[SU_PATH], t[SU_PATH];
        if (ph->kind == SYSHOST_SETUP_EXEC && su_find_tool(s, ph, b, sizeof b, t, sizeof t) != 0) {
            snprintf(s->valid.detail, sizeof s->valid.detail, "the build tool is not installed");
            problem(s, SYSHOST_SETUP_PR_NO_BUILDER, NULL);
            return;
        }
    }
    if (h && h->ram_floor_mb && f.mem_mb && f.mem_mb < h->ram_floor_mb) {
        snprintf(s->valid.detail, sizeof s->valid.detail, "%llu MB free memory, the build needs %u MB",
                 (unsigned long long)f.mem_mb, h->ram_floor_mb);
        problem(s, SYSHOST_SETUP_PR_NO_BUILDER, NULL);
        return;
    }
    if (h && h->disk_bytes && f.disk_free && f.disk_free < h->disk_bytes) {
        snprintf(s->valid.detail, sizeof s->valid.detail, "%.1f GB free on the drive of %.60s, the build needs %.1f GB",
                 (double)f.disk_free / 1e9, p->data_dir, (double)h->disk_bytes / 1e9);
        problem(s, SYSHOST_SETUP_PR_NO_SPACE, NULL);
        return;
    }
    int32_t mode = 0;
    char t[16];
    su_setting(p, "setup_jobs", &mode, t, sizeof t);
    if (mode < 0 || mode > 2) mode = 0;
    s->jobs = su_jobs(&f, mode, h ? h->job_mb : 0);
    // the ETA weights: this device's timings, else the port's measured hint, else 60 s
    memset(&s->eta, 0, sizeof s->eta);
    s->eta.n = (uint32_t)s->n_todo;
    s->eta.rough = 0;
    for (int k = 0; k < s->n_todo; k++) {
        int i = s->todo[k];
        double sec = su_timing_lookup(s->setup_dir, p->phases[i].id, su_phase_key(p, (uint32_t)i, s->j.build_id));
        if (sec <= 0) { s->eta.rough = 1; sec = h && h->seconds ? h->seconds[i] : 60; }
        s->eta.expect[k] = sec > 0 ? sec : 1;
    }
    su_eta_reset(&s->eta);
    s->quit_after = 0;
    go(s, SYSHOST_SETUP_PG_BUILDING);
    if (su_run_start(s) != 0) { snprintf(s->fail, sizeof s->fail, "cannot start the build thread"); go(s, SYSHOST_SETUP_PG_FAILED); }
}

// ---- input
static void act(SyshostSetup *s, const Row *r, uint32_t ev) {
    switch (r->act) {
    case A_FIND:
        if (s->page == SYSHOST_SETUP_PG_PROBLEM) { su_scan_start(s); s->seq++; break; }   // "Find them again": the tick picks the hit
        if (atomic_load(&s->scan_done) && !s->scan_started && s->n_hits) { go(s, SYSHOST_SETUP_PG_FOUND); break; }
        if (atomic_load(&s->scan_done)) su_scan_start(s);
        go(s, SYSHOST_SETUP_PG_SCANNING);
        break;
    case A_CHOOSE: enter_pick(s); break;
    case A_OPTIONS: go(s, SYSHOST_SETUP_PG_OPTIONS); break;
    case A_DETAILS: toggle_view(s); break;
    case A_QUIT: case A_LATER: s->quit_after = 2; break;
    case A_HIT: { char p[SU_PATH]; pthread_mutex_lock(&s->scan_mu); snprintf(p, sizeof p, "%s", s->hits[r->idx]); pthread_mutex_unlock(&s->scan_mu); validate_and_go(s, p); break; }
    case A_BACK:
        if (s->page == SYSHOST_SETUP_PG_DETAILS) { s->page = s->prev_page, s->problem = s->prev_problem; s->seq++; s->cursor = 0; }
        else go(s, s->dump[0] ? SYSHOST_SETUP_PG_REVIEW : SYSHOST_SETUP_PG_WELCOME);
        break;
    case A_START: case A_RETRY: case A_CONTINUE: case A_REBUILD:
        if (s->page == SYSHOST_SETUP_PG_OPTIONS) { go(s, s->dump[0] ? SYSHOST_SETUP_PG_REVIEW : SYSHOST_SETUP_PG_WELCOME); break; }
        if (s->page == SYSHOST_SETUP_PG_PROBLEM && s->problem_path[0]) { validate_and_go(s, s->problem_path); break; }
        start_build(s);
        break;
    case A_CANCEL: if (!atomic_load(&s->cancel)) go(s, SYSHOST_SETUP_PG_CANCEL); break;
    case A_KEEP: go(s, SYSHOST_SETUP_PG_BUILDING); break;
    case A_STOP: su_run_cancel(s); go(s, SYSHOST_SETUP_PG_BUILDING); break;
    case A_SKIP: su_run_skip(s); s->seq++; break;
    case A_USE_DIR: validate_and_go(s, s->cwd); break;
    case A_UP_DIR: up_dir(s); break;
    case A_ENTER: {
        char p[SU_PATH];
        snprintf(p, sizeof p, "%.255s/%.250s", s->cwd, s->ent[r->idx].name);
        if (s->ent[r->idx].file) { validate_and_go(s, p); break; }   // a game file
        snprintf(s->cwd, sizeof s->cwd, "%s", p); list_cwd(s); s->cursor = 0; s->seq++;
        break;
    }
    case A_COPYMODE: s->copy_folders = !s->copy_folders; s->seq++; break;
    case A_ROOT: snprintf(s->cwd, sizeof s->cwd, "%s", s->roots[r->idx].path); list_cwd(s); s->cursor = 0; s->seq++; break;
    case A_OPT: opt_step(s, r->idx, (ev & SYSHOST_SETUP_NAV_LEFT) ? -1 : 1); break;
    case A_STOP_SCAN: su_scan_join(s); s->scan_then_found = 0; go(s, SYSHOST_SETUP_PG_WELCOME); break;
    default: break;
    }
}
static Row *g_rows;   // scratch for one engine at a time on the main thread (rows can be thousands in a big folder)
static int rows_now(SyshostSetup *s, Row **out) {
    if (!g_rows) g_rows = malloc(sizeof(Row) * MAXROWS);
    *out = g_rows;
    return g_rows ? build_rows(s, g_rows) : 0;
}
int syshost_setup_input(SyshostSetup *s, const SyshostSetupNav *nav) {
    if (!s || !nav || nav->size < offsetof(SyshostSetupNav, path) + sizeof(const char *)) return SYSHOST_SETUP_E_INVALID;
    uint32_t ev = nav->events;
    if (ev & SYSHOST_SETUP_NAV_QUIT) {
        if (s->page == SYSHOST_SETUP_PG_BUILDING || s->page == SYSHOST_SETUP_PG_CANCEL) { su_run_cancel(s); s->quit_after = 1; }
        else s->quit_after = 2;
        return 0;
    }
    // the details key; the pad's X too on every page but the picker (there it is "Use this folder")
    if ((ev & SYSHOST_SETUP_NAV_DETAILS) || ((ev & SYSHOST_SETUP_NAV_X) && s->page != SYSHOST_SETUP_PG_PICK)) { toggle_view(s); return 0; }
    if (nav->path && nav->path[0]) {
        if (s->page != SYSHOST_SETUP_PG_BUILDING && s->page != SYSHOST_SETUP_PG_CANCEL) validate_and_go(s, nav->path);
        return 0;
    }
    Row *R;
    int n = rows_now(s, &R);
    if (nav->select >= 0 && nav->select < n) { s->cursor = nav->select; s->seq++; }
    if (n) {
        if (ev & SYSHOST_SETUP_NAV_UP) s->cursor = s->cursor > 0 ? s->cursor - 1 : n - 1;
        if (ev & SYSHOST_SETUP_NAV_DOWN) s->cursor = s->cursor + 1 < n ? s->cursor + 1 : 0;
        if (ev & SYSHOST_SETUP_NAV_PAGE_UP) s->cursor = s->cursor > 20 ? s->cursor - 20 : 0;
        if (ev & SYSHOST_SETUP_NAV_PAGE_DN) s->cursor = s->cursor + 20 < n ? s->cursor + 20 : n - 1;
        if (ev & SYSHOST_SETUP_NAV_HOME) s->cursor = 0;
        if (ev & (SYSHOST_SETUP_NAV_UP | SYSHOST_SETUP_NAV_DOWN | SYSHOST_SETUP_NAV_PAGE_UP | SYSHOST_SETUP_NAV_PAGE_DN | SYSHOST_SETUP_NAV_HOME)) s->seq++;
    }
    const Row *cur = n && s->cursor < n ? &R[s->cursor] : NULL;
    if (s->page == SYSHOST_SETUP_PG_PICK) {
        if (ev & SYSHOST_SETUP_NAV_X) { if (s->cwd[0]) validate_and_go(s, s->cwd); return 0; }
        if (ev & SYSHOST_SETUP_NAV_HIDDEN) {
            s->show_hidden = !s->show_hidden;
            if (s->cfg.hidden_changed) s->cfg.hidden_changed(s->cfg.user, s->show_hidden);
            list_cwd(s);
            s->cursor = 0, s->seq++;
            return 0;
        }
        if (ev & SYSHOST_SETUP_NAV_Y) { s->cwd[0] = 0; list_cwd(s); s->cursor = 0; s->seq++; return 0; }
        if (ev & SYSHOST_SETUP_NAV_BACK) { if (s->cwd[0]) up_dir(s); else go(s, s->dump[0] ? SYSHOST_SETUP_PG_REVIEW : SYSHOST_SETUP_PG_WELCOME); return 0; }
    }
    if (cur && cur->act == A_OPT && (ev & (SYSHOST_SETUP_NAV_LEFT | SYSHOST_SETUP_NAV_RIGHT))) { act(s, cur, ev); return 0; }
    if (ev & SYSHOST_SETUP_NAV_BACK) {
        switch (s->page) {
        case SYSHOST_SETUP_PG_BUILDING: if (!atomic_load(&s->cancel)) go(s, SYSHOST_SETUP_PG_CANCEL); break;
        case SYSHOST_SETUP_PG_CANCEL: go(s, SYSHOST_SETUP_PG_BUILDING); break;
        case SYSHOST_SETUP_PG_OPTIONS: case SYSHOST_SETUP_PG_FOUND: case SYSHOST_SETUP_PG_PROBLEM: case SYSHOST_SETUP_PG_DETAILS:
            act(s, &(Row){.act = A_BACK}, 0); break;
        case SYSHOST_SETUP_PG_SCANNING: act(s, &(Row){.act = A_STOP_SCAN}, 0); break;
        default: break;
        }
        return 0;
    }
    if (cur && ((ev & SYSHOST_SETUP_NAV_ACCEPT) || (nav->activate && nav->select >= 0))) act(s, cur, ev);
    return 0;
}

// ---- the view
static void body(SyshostSetupView *v, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void body(SyshostSetupView *v, const char *fmt, ...) {
    if (v->n_body >= SYSHOST_SETUP_BODY) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(v->body[v->n_body++], SYSHOST_SETUP_TEXT, fmt, ap);
    va_end(ap);
}
// a byte count for people: "812 KB", "34.2 MB", "1.27 GB"
static const char *size_text(uint64_t b, char *out, size_t n) {
    if (b >= 1000000000ull) snprintf(out, n, "%.2f GB", (double)b / 1e9);
    else if (b >= 1000000ull) snprintf(out, n, "%.1f MB", (double)b / 1e6);
    else snprintf(out, n, "%llu KB", (unsigned long long)((b + 999) / 1000));
    return out;
}
// a long line (a plug-in's reason) over as many body lines as it needs, broken at spaces
static void body_wrap(SyshostSetupView *v, const char *text) {
    const size_t w = SYSHOST_SETUP_TEXT - 1;
    while (text && *text && v->n_body < SYSHOST_SETUP_BODY) {
        size_t n = strlen(text);
        if (n > w) {
            n = w;
            while (n > w / 2 && text[n] != ' ') n--;
            if (text[n] != ' ') n = w;
        }
        snprintf(v->body[v->n_body++], SYSHOST_SETUP_TEXT, "%.*s", (int)n, text);
        text += n;
        while (*text == ' ') text++;
    }
}
static void mmss(double sec, char *out, size_t n) {
    long t = (long)sec;
    if (t >= 3600) snprintf(out, n, "%ld:%02ld:%02ld", t / 3600, t / 60 % 60, t % 60);
    else snprintf(out, n, "%ld:%02ld", t / 60, t % 60);
}
// paths: the folder lines too (the verbose page; syshost_setup_explain's no-screen text); terse: cause and action only
static void problem_text(SyshostSetup *s, SyshostSetupView *v, int paths) {
    const char *game = s->port->game ? s->port->game : "the game";
    switch (s->problem) {
    case SYSHOST_SETUP_PR_NOT_FOUND:
        snprintf(v->title, sizeof v->title, "No game files here");
        if (paths) body(v, "%.90s", s->problem_path);
        body(v, "Choose the folder that holds exefs/ (main, main.npdm) and romfs/.");
        break;
    case SYSHOST_SETUP_PR_PACKAGED:
        if (s->valid.hint[0]) {   // a plug-in reads the file but can't use it: its reason
            snprintf(v->title, sizeof v->title, "This game file can't be used");
            body_wrap(v, s->valid.hint);
            break;
        }
        snprintf(v->title, sizeof v->title, "This is a packaged copy");
        body(v, "Extract it first with your own tools and keys, then choose the folder,");
        body(v, "or install the game-file plug-in next to this app (plugins folder) to play it as it is.");
        break;
    case SYSHOST_SETUP_PR_KEYS:
        snprintf(v->title, sizeof v->title, "Your console's keys are needed");
        body(v, "This game file needs %.70s.", s->valid.detail[0] ? s->valid.detail : "your keys file");
        if (paths || s->verbose) body_wrap(v, s->valid.hint);
        body(v, "Put it beside the game file or in your emulator's keys folder, then try again.");
        break;
    case SYSHOST_SETUP_PR_WRONG_GAME:
        snprintf(v->title, sizeof v->title, "These files are another game");
        body(v, "Found title %s, this needs %s.", s->valid.detail, s->port->expect.title_id ? s->port->expect.title_id : "?");
        break;
    case SYSHOST_SETUP_PR_WRONG_VERSION: {
        snprintf(v->title, sizeof v->title, "Another version of %.60s", game);
        char want[80] = "";
        for (uint32_t i = 0; s->port->version_names && i < s->port->expect.n_build_ids && strlen(want) < 60; i++)
            snprintf(want + strlen(want), sizeof want - strlen(want), "%s%s", i ? ", " : "", s->port->version_names[i]);
        body(v, "Found %s, this build needs %s.", s->valid.detail, want[0] ? want : "another version");
        if (s->valid.hint[0]) body_wrap(v, s->valid.hint);
        break;
    }
    case SYSHOST_SETUP_PR_UPDATE_ONLY:
        snprintf(v->title, sizeof v->title, "Only the update?");
        body(v, "This looks like the update without the base game. Choose the base game's files.");
        break;
    case SYSHOST_SETUP_PR_INCOMPLETE:
        snprintf(v->title, sizeof v->title, "Some game files are missing");
        body(v, "Missing: %s. Extract the whole game again.", s->valid.detail);
        break;
    case SYSHOST_SETUP_PR_NO_SPACE:
        snprintf(v->title, sizeof v->title, "Not enough free space");
        body(v, "%s", s->valid.detail);
        break;
    case SYSHOST_SETUP_PR_NO_ACCESS:
        snprintf(v->title, sizeof v->title, "Cannot open that folder");
        if (paths) body(v, "%.90s", s->problem_path);
        body(v, "Check its permissions (or the app's folder access) and try again.");
        break;
    case SYSHOST_SETUP_PR_NO_BUILDER:
        snprintf(v->title, sizeof v->title, "Cannot build the game on this device");
        body(v, "%s.", s->valid.detail[0] ? s->valid.detail : "the build tool is not installed");
        body(v, "Install the builder folder (builder/ or ports/.nxbuilder/) and try again.");
        break;
    case SYSHOST_SETUP_PR_DUMP_GONE:
        snprintf(v->title, sizeof v->title, "Game files not found");
        body(v, "They were at %.80s", s->problem_path);
        body(v, "Insert the drive or card that holds them, or choose where they are now.");
        break;
    default: snprintf(v->title, sizeof v->title, "Problem %u", s->problem); break;
    }
}
// the verbose problem page's extra lines: what was checked and where
static void problem_extras(SyshostSetup *s, SyshostSetupView *v) {
    if (s->problem_path[0] && s->problem != SYSHOST_SETUP_PR_NOT_FOUND && s->problem != SYSHOST_SETUP_PR_NO_ACCESS &&
        s->problem != SYSHOST_SETUP_PR_DUMP_GONE) body(v, "Folder: %.85s", s->problem_path);
    if (s->valid.root[0] && strcmp(s->valid.root, s->problem_path)) body(v, "Game root: %.80s", s->valid.root);
    if (s->port->data_dir) body(v, "Data folder: %.80s", s->port->data_dir);
}
// The details lines (the details page, and the verbose building page): device facts, jobs, the log and its tail
static void details_text(SyshostSetup *s, SyshostSetupView *v, int head) {
    const SyshostSetupPort *p = s->port;
    SuFacts f;
    su_facts(&s->cfg, p->data_dir, &f);
    if (head) {
        body(v, "%.60s %.30s", p->game ? p->game : "the game", p->app_version ? p->app_version : "");
        body(v, "Game files: %.80s", s->dump[0] ? s->dump : "(none)");
        body(v, "Data folder: %.80s", p->data_dir);
        body(v, "Library: %.85s", s->lib);
        body(v, "Code id: %.80s", p->lib_id ? p->lib_id : "");
    }
    body(v, "Cores %u, free memory %llu MB, free disk %.1f GB", f.cores, (unsigned long long)f.mem_mb, (double)f.disk_free / 1e9);
    if (f.temp_c > -1000) body(v, "Temperature %d C", f.temp_c);
    pthread_mutex_lock(&s->mu);
    // the builder's code facts (one line each, updating): target, the module now, its sizes, all compiled so far
    if (s->isa[0]) body(v, "Target: %.86s", s->isa);
    if (s->have_code) {
        char a[24], b[24];
        if (!s->mod[0]) body(v, "Module: none yet (reading the game code)");
        else if (s->mod_units) body(v, "Module: %.30s (%u of %u parts compiled)", s->mod, s->mod_done, s->mod_units);
        else body(v, "Module: %.30s", s->mod);
        if (s->mod[0]) body(v, "Module code: %s in the game, %s compiled so far", size_text(s->mod_in, a, sizeof a), size_text(s->mod_out, b, sizeof b));
        body(v, "Compiled code so far: %s", size_text(s->code_out, a, sizeof a));
    }
    for (uint32_t i = 0; i < SYSHOST_SETUP_IO_DETAIL_ROWS; i++) if (s->cdetail[i][0]) body(v, "%.90s", s->cdetail[i]);
    if (s->jobs) body(v, "Build jobs %u %s", s->jobs, s->note);
    if (s->logpath[0]) body(v, "Log: %.85s", s->logpath);
    for (int i = 0; i < SU_LOG_TAIL; i++) if (s->tail[i][0]) body(v, "  %.88s", s->tail[i]);
    pthread_mutex_unlock(&s->mu);
}
static void fill_view(SyshostSetup *s, SyshostSetupView *v) {
    const SyshostSetupPort *p = s->port;
    const char *game = p->game ? p->game : "the game";
    memset(v, 0, sizeof *v);
    v->size = sizeof *v;
    v->page = s->page, v->problem = s->page == SYSHOST_SETUP_PG_PROBLEM ? s->problem : 0, v->seq = s->seq;
    v->progress_permille = -1;
    v->layout = SYSHOST_SETUP_LAYOUT_PANEL;
    // the hint names the view key: X (the pad) / Tab (keyboard; V and F1 too, L3+R3 and Guide on the pad)
    const char *vk = has_verbose(s->page) && s->verbose ? "X/Tab: less" : "X/Tab: details";
    snprintf(v->footer, sizeof v->footer, "A: select  B: back  %s", vk);
    switch (s->page) {
    case SYSHOST_SETUP_PG_WELCOME:
        snprintf(v->title, sizeof v->title, "%.80s", game);
        body(v, "This needs your own copy of the game files. Nothing is uploaded.");
        if (s->msg[0]) body(v, "%s", s->msg);
        break;
    case SYSHOST_SETUP_PG_SCANNING:
        snprintf(v->title, sizeof v->title, "Looking for %.70s...", game);
        for (int i = 0; i < s->n_roots && v->n_body < 8; i++) body(v, "%.90s", s->roots[i].path);
        break;
    case SYSHOST_SETUP_PG_FOUND:
        snprintf(v->title, sizeof v->title, "Found %.80s", game);
        body(v, s->n_hits == 1 ? "Use these files?" : "Which copy should be used?");
        break;
    case SYSHOST_SETUP_PG_PICK:
        v->layout = SYSHOST_SETUP_LAYOUT_FULL;
        snprintf(v->title, sizeof v->title, "%.90s", s->cwd[0] ? s->cwd : "Choose the folder with the game files");
        if (s->cwd[0] && s->ent_err) body(v, "Cannot read this folder (%s)", strerror(s->ent_err));
        snprintf(v->footer, sizeof v->footer, "A open  X use  B up  Select hidden");
        break;
    case SYSHOST_SETUP_PG_PROBLEM:   // terse: the cause and the action in the safe zone; verbose: the paths too, full box
        v->layout = s->verbose ? SYSHOST_SETUP_LAYOUT_FULL : SYSHOST_SETUP_LAYOUT_PANEL;
        problem_text(s, v, s->verbose);
        if (s->verbose) problem_extras(s, v);
        break;
    case SYSHOST_SETUP_PG_OPTIONS:
        v->layout = SYSHOST_SETUP_LAYOUT_FULL;
        snprintf(v->title, sizeof v->title, "Options (change later in the menu: L3+R3)");
        snprintf(v->footer, sizeof v->footer, "Left/Right: change   A: select   B: back");
        break;
    case SYSHOST_SETUP_PG_REVIEW: {
        snprintf(v->title, sizeof v->title, "Ready to set up %.70s", game);
        double total = 0;
        int rough = 0;
        for (int k = 0; k < s->n_todo; k++) {
            int i = s->todo[k];
            double sec = su_timing_lookup(s->setup_dir, p->phases[i].id, su_phase_key(p, (uint32_t)i, s->j.build_id));
            if (sec <= 0) { rough = 1; sec = p->hints && p->hints->seconds ? p->hints->seconds[i] : 60; }
            total += sec;
            if (s->verbose) body(v, "%d. %.80s", k + 1, p->phases[i].label ? p->phases[i].label : p->phases[i].id);
        }
        const int min = (int)(total / 60.0 + 0.999);
        if (s->verbose) {
            body(v, "Time: about %d min%s", min, rough ? " (first build on this device: a rough estimate)" : "");
            if (p->hints && p->hints->disk_bytes) body(v, "Disk needed: %.1f GB", (double)p->hints->disk_bytes / 1e9);
        } else {   // terse: one line (the steps are listed in the verbose view)
            char disk[40] = "";
            if (p->hints && p->hints->disk_bytes) snprintf(disk, sizeof disk, ", %.1f GB of disk", (double)p->hints->disk_bytes / 1e9);
            body(v, "%d step%s, about %d min%s%s", s->n_todo, s->n_todo == 1 ? "" : "s", min, disk, rough ? " (rough estimate)" : "");
        }
        if (s->msg[0]) body(v, "%s", s->msg);
        if (s->verbose) v->layout = SYSHOST_SETUP_LAYOUT_FULL;
        break;
    }
    case SYSHOST_SETUP_PG_BUILDING: case SYSHOST_SETUP_PG_CANCEL: {
        pthread_mutex_lock(&s->mu);
        int k = s->cur;
        if (k >= 0 && k < s->n_todo) {
            const SyshostSetupPhase *ph = &p->phases[s->todo[k]];
            snprintf(v->phase, sizeof v->phase, "Step %d of %d: %.70s", k + 1, s->n_todo, s->step[0] ? s->step : ph->label);
            if (s->cnt_total) snprintf(v->count, sizeof v->count, "%llu of %llu", (unsigned long long)s->cnt_done, (unsigned long long)s->cnt_total);
            double f = s->p_total ? (double)s->p_done / (double)s->p_total : 0;
            double tr = (double)(su_mono_ns() - s->t_run0) / 1e9, tp = (double)(su_mono_ns() - s->t_phase0) / 1e9;
            if (s->eta.cur != k) { s->eta.cur = k; s->eta.last_t = 0; s->eta.last_f = 0; s->eta.rate = 0; }
            su_eta_sample(&s->eta, tr, tp, f);
            mmss(tr, v->elapsed, sizeof v->elapsed);
        }
        v->progress_permille = (int32_t)su_eta_permille(&s->eta);
        su_eta_text(&s->eta, v->eta, sizeof v->eta);
        if (s->quiet && !v->eta[0]) snprintf(v->eta, sizeof v->eta, "working...");
        pthread_mutex_unlock(&s->mu);
        snprintf(v->title, sizeof v->title, s->updating ? "Updating %.60s for this version" : "Setting up %.70s", game);
        if (atomic_load(&s->cancel)) body(v, "Stopping: finished work is kept.");
        if (s->page == SYSHOST_SETUP_PG_CANCEL) body(v, "Stop now? Finished work is kept.");
        if (s->page == SYSHOST_SETUP_PG_BUILDING) snprintf(v->footer, sizeof v->footer, "B: cancel  %s", vk);
        if (s->verbose) { v->layout = SYSHOST_SETUP_LAYOUT_FULL; details_text(s, v, 0); }   // verbose: jobs, device, log tail
        break;
    }
    case SYSHOST_SETUP_PG_RESUME:
        snprintf(v->title, sizeof v->title, "Setup was interrupted");
        body(v, "It got to %u %%. Continue where it stopped?", s->eta.permille / 10);
        { long left = (long)((s->cfg.resume_ms ? s->cfg.resume_ms : 10000) / 1000) - (long)((s->now - s->t_page) / 1000000000ull);
          body(v, "Continuing in %ld s.", left > 0 ? left : 0); }
        break;
    case SYSHOST_SETUP_PG_FAILED:
        snprintf(v->title, sizeof v->title, "Setup failed");
        pthread_mutex_lock(&s->mu);
        if (!s->verbose) {   // terse: the cause and the action in the safe zone; the log is one key away
            body(v, "%.90s", s->fail[0] ? s->fail : s->j.fail);
            body(v, "Try again, or open the details (X/Tab) for the log.");
            pthread_mutex_unlock(&s->mu);
            break;
        }
        v->layout = SYSHOST_SETUP_LAYOUT_FULL;
        body(v, "Step: %s", s->fail_phase[0] ? s->fail_phase : "?");
        body(v, "%.90s", s->fail[0] ? s->fail : s->j.fail);
        if (s->logpath[0]) body(v, "Log: %.85s", s->logpath);
        for (int i = 0; i < SU_LOG_TAIL; i++) if (s->tail[i][0]) body(v, "  %.88s", s->tail[i]);
        pthread_mutex_unlock(&s->mu);
        break;
    case SYSHOST_SETUP_PG_DONE:
        snprintf(v->title, sizeof v->title, "Starting %.80s...", game);
        break;
    case SYSHOST_SETUP_PG_DETAILS: {
        v->layout = SYSHOST_SETUP_LAYOUT_FULL;
        snprintf(v->title, sizeof v->title, "Details");
        details_text(s, v, 1);
        snprintf(v->footer, sizeof v->footer, "B: back  X/Tab: close");
        break;
    }
    case SYSHOST_SETUP_PG_UPDATE:
        snprintf(v->title, sizeof v->title, "%.70s needs its game code rebuilt", game);
        body(v, "This app version needs new game code. Your game files and saves are kept.");
        break;
    case SYSHOST_SETUP_PG_BUSY:
        snprintf(v->title, sizeof v->title, "Setup is running in another window");
        break;
    default: break;
    }
    Row *R;
    int n = rows_now(s, &R);
    if (s->cursor >= n) s->cursor = n ? n - 1 : 0;
    v->cursor = n ? s->cursor : -1;
    v->row_total = (uint32_t)n;
    int first = 0;
    if (n > SYSHOST_SETUP_ROWS) { first = s->cursor - SYSHOST_SETUP_ROWS / 2; if (first < 0) first = 0; if (first > n - SYSHOST_SETUP_ROWS) first = n - SYSHOST_SETUP_ROWS; }
    v->row_first = (uint32_t)first;
    for (int i = first; i < n && v->n_rows < SYSHOST_SETUP_ROWS; i++) {
        SyshostSetupViewRow *o = &v->rows[v->n_rows++];
        snprintf(o->text, sizeof o->text, "%s", R[i].text);
        snprintf(o->value, sizeof o->value, "%s", R[i].value);
        o->icon = R[i].icon, o->flags = R[i].flags;
    }
    if (n && s->cursor < n && R[s->cursor].help[0]) snprintf(v->help, sizeof v->help, "%s", R[s->cursor].help);
}
static void log_view(SyshostSetup *s, const SyshostSetupView *v) {
    su_log(s, "[setup] page %s%s%u", page_name(v->page), v->problem ? " problem " : "", v->problem ? v->problem : 0);
    su_log(s, "[setup] | %s", v->title);
    for (uint32_t i = 0; i < v->n_body; i++) su_log(s, "[setup] | %s", v->body[i]);
    for (uint32_t i = 0; i < v->n_rows && i < 12; i++)
        su_log(s, "[setup] | %c %s%s%s", (int32_t)(v->row_first + i) == v->cursor ? '>' : ' ', v->rows[i].text, v->rows[i].value[0] ? ": " : "", v->rows[i].value);
}

// ---- the test script: NXGLUE_DEBUG_SCRIPT=setup_script="<ms>:<action>,..." ; <ms> counts from the previous step
static void script_parse(SyshostSetup *s, const char *src) {
    if (!src || !src[0]) return;
    char *dup = strdup(src), *save = NULL;
    for (char *t = strtok_r(dup, ",", &save); t; t = strtok_r(NULL, ",", &save)) {
        char *c = strchr(t, ':');
        if (!c) continue;
        SuStep *ns = realloc(s->script, sizeof *ns * (size_t)(s->n_script + 1));
        if (!ns) break;
        s->script = ns;
        s->script[s->n_script].ms = (uint32_t)strtoul(t, NULL, 10);
        snprintf(s->script[s->n_script].act, SU_PATH, "%s", c + 1);
        s->n_script++;
    }
    free(dup);
}
static void script_step(SyshostSetup *s) {
    if (s->script_pos >= s->n_script) return;
    SuStep *st = &s->script[s->script_pos];
    if (s->now < s->t_step + (uint64_t)st->ms * 1000000ull) return;
    const char *a = st->act;
    SyshostSetupNav nav = {.size = sizeof nav, .select = -1};
    if (!strncmp(a, "wait:phase:", 11)) {   // the running phase is this id
        pthread_mutex_lock(&s->mu);
        int k = s->cur, on = k >= 0 && k < s->n_todo && !strcmp(s->port->phases[s->todo[k]].id, a + 11);
        pthread_mutex_unlock(&s->mu);
        if (!on) return;
    } else if (!strncmp(a, "wait:", 5)) { if (strcmp(page_name(s->page), a + 5)) return; }
    else if (!strncmp(a, "pick:", 5)) { nav.path = a + 5; syshost_setup_input(s, &nav); }
    else if (!strncmp(a, "set:", 4)) {
        char k[64];
        const char *eq = strchr(a + 4, '=');
        snprintf(k, sizeof k, "%.*s", eq ? (int)(eq - a - 4) : 0, a + 4);
        for (int i = 0; eq && i < s->n_opt; i++)
            if (!strcmp(s->opt[i].it->key, k) && s->opt[i].list->set_text &&
                s->opt[i].list->set_text(s->opt[i].list->ctx, s->opt[i].it->id, eq + 1, SETDESC_ORIGIN_MENU) >= 0) {
                if (s->opt[i].list->get) s->opt[i].list->get(s->opt[i].list->ctx, s->opt[i].it->id, &s->opt[i].v);
                s->seq++;
            }
    } else if (!strcmp(a, "cancel")) { if (s->page == SYSHOST_SETUP_PG_BUILDING || s->page == SYSHOST_SETUP_PG_CANCEL) act(s, &(Row){.act = A_STOP}, 0); }
    else if (!strcmp(a, "skip")) { if (s->page == SYSHOST_SETUP_PG_BUILDING) act(s, &(Row){.act = A_SKIP}, 0); }
    else {
        static const struct { const char *n; uint32_t b; } k[] = {
            {"up", SYSHOST_SETUP_NAV_UP}, {"down", SYSHOST_SETUP_NAV_DOWN}, {"left", SYSHOST_SETUP_NAV_LEFT}, {"right", SYSHOST_SETUP_NAV_RIGHT},
            {"accept", SYSHOST_SETUP_NAV_ACCEPT}, {"a", SYSHOST_SETUP_NAV_ACCEPT}, {"back", SYSHOST_SETUP_NAV_BACK}, {"b", SYSHOST_SETUP_NAV_BACK},
            {"x", SYSHOST_SETUP_NAV_X}, {"y", SYSHOST_SETUP_NAV_Y}, {"details", SYSHOST_SETUP_NAV_DETAILS}, {"quit", SYSHOST_SETUP_NAV_QUIT},
            {"hidden", SYSHOST_SETUP_NAV_HIDDEN}, {"pgup", SYSHOST_SETUP_NAV_PAGE_UP}, {"pgdn", SYSHOST_SETUP_NAV_PAGE_DN}};
        for (size_t i = 0; i < sizeof k / sizeof *k; i++) if (!strcmp(a, k[i].n)) nav.events = k[i].b;
        if (nav.events) syshost_setup_input(s, &nav);
        else su_log(s, "[setup] script: unknown action '%s'", a);
    }
    s->script_pos++;
    s->t_step = s->now;
}

// ---- open / tick / close
int syshost_setup_open(const SyshostSetupPort *p, const SyshostSetupCfg *cfg, SyshostSetup **out) {
    if (!out) return SYSHOST_SETUP_E_INVALID;
    *out = NULL;
    if (!port_ok(p) || (cfg && cfg->size < offsetof(SyshostSetupCfg, recheck_ms) + sizeof(uint32_t))) return SYSHOST_SETUP_E_INVALID;
    for (uint32_t i = 0; i < p->n_phases; i++)
        if (!p->phases[i].id || (p->phases[i].kind != SYSHOST_SETUP_EXEC && p->phases[i].kind != SYSHOST_SETUP_CALL) ||
            (p->phases[i].kind == SYSHOST_SETUP_EXEC && !p->phases[i].argv)) return SYSHOST_SETUP_E_INVALID;
    SyshostSetup *s = calloc(1, sizeof *s);
    if (!s) return SYSHOST_SETUP_E_NO_MEMORY;
    s->port = p;
    if (cfg) memcpy(&s->cfg, cfg, cfg->size < sizeof s->cfg ? cfg->size : sizeof s->cfg);
    s->show_hidden = s->cfg.size >= offsetof(SyshostSetupCfg, show_hidden) + sizeof s->cfg.show_hidden ? s->cfg.show_hidden != 0 : 0;
    if (cfg && cfg->facts) { memcpy(&s->facts_copy, cfg->facts, cfg->facts->size < sizeof s->facts_copy ? cfg->facts->size : sizeof s->facts_copy); s->cfg.facts = &s->facts_copy; }
    pthread_mutex_init(&s->mu, NULL);
    pthread_mutex_init(&s->scan_mu, NULL);
    atomic_store(&s->scan_done, 1);
    atomic_store(&s->run_done, 1);
    s->cur = -1;
    s->eta.cur = -1;
    s->n_rows_cache = -1;
    setup_dir_of(p, s->setup_dir, sizeof s->setup_dir);
    snprintf(s->work_dir, sizeof s->work_dir, "%s/work", s->setup_dir);
    su_mkdirs(s->setup_dir);
    s->now = s->t_open = s->t_step = su_mono_ns();
    script_parse(s, nxglue_getenv("NXGLUE_DEBUG_SCRIPT:setup_script"));
    load_opts(s);
    s->lock_fd = su_lock(s->setup_dir);
    if (s->lock_fd < 0) { go(s, SYSHOST_SETUP_PG_BUSY); *out = s; return 0; }
    int have = su_journal_read(s->setup_dir, &s->j) == 0;
    Eval e;
    evaluate(p, s->setup_dir, &s->j, have, &e);
    if (!have) memset(&s->j, 0, sizeof s->j);
    snprintf(s->dump, sizeof s->dump, "%s", e.state == SYSHOST_SETUP_NEED_SETUP ? "" : s->j.dump);
    memcpy(s->todo, e.todo, sizeof s->todo);
    s->n_todo = e.n_todo;
    snprintf(s->lib, sizeof s->lib, "%s", e.lib[0] ? e.lib : p->lib_path);
    su_log(s, "[setup] open %s: %s", p->game ? p->game : "?", e.why);
    switch (e.state) {
    case SYSHOST_SETUP_READY: go(s, SYSHOST_SETUP_PG_DONE); break;
    case SYSHOST_SETUP_NEED_SETUP:
        if (s->cfg.dump_dir && s->cfg.dump_dir[0]) { go(s, SYSHOST_SETUP_PG_WELCOME); validate_and_go(s, s->cfg.dump_dir); }
        else { go(s, SYSHOST_SETUP_PG_WELCOME); su_scan_start(s); }
        break;
    case SYSHOST_SETUP_DUMP_GONE:
        // never the first-time page for a dump that moved: "files not found", re-checked every 5 s
        problem(s, SYSHOST_SETUP_PR_DUMP_GONE, s->j.dump);
        snprintf(s->dump, sizeof s->dump, "%s", s->j.dump);
        break;
    case SYSHOST_SETUP_RESUME: s->eta.permille = e.permille; go(s, SYSHOST_SETUP_PG_RESUME); break;
    case SYSHOST_SETUP_UPDATE:
        s->updating = 1;
        if (syshost_setup_update_policy(p) == SYSHOST_SETUP_UPDATE_REBUILD) start_build(s);
        else go(s, SYSHOST_SETUP_PG_UPDATE);
        break;
    default:
        if (s->j.run == SU_RUN_FAILED) { snprintf(s->fail, sizeof s->fail, "%s", s->j.fail); go(s, SYSHOST_SETUP_PG_FAILED); }
        else go(s, SYSHOST_SETUP_PG_REVIEW);
        break;
    }
    *out = s;
    return 0;
}

uint32_t syshost_setup_tick(SyshostSetup *s, uint64_t now_ns, SyshostSetupView *view) {
    if (!s) return SYSHOST_SETUP_T_QUIT;
    s->now = now_ns ? now_ns : su_mono_ns();
    uint32_t seq0 = s->seq;
    script_step(s);
    uint64_t recheck = (uint64_t)(s->cfg.recheck_ms ? s->cfg.recheck_ms : 5000) * 1000000ull;
    switch (s->page) {
    case SYSHOST_SETUP_PG_WELCOME:
        if (atomic_load(&s->scan_done) && s->scan_started) {
            su_scan_join(s);
            if (s->n_hits) go(s, SYSHOST_SETUP_PG_FOUND);
            else { snprintf(s->msg, sizeof s->msg, "No game files found in the usual places."); s->seq++; }
        }
        break;
    case SYSHOST_SETUP_PG_SCANNING:
        if (atomic_load(&s->scan_done)) {
            su_scan_join(s);
            if (s->n_hits) go(s, SYSHOST_SETUP_PG_FOUND);
            else { snprintf(s->msg, sizeof s->msg, "No game files found in the usual places."); go(s, SYSHOST_SETUP_PG_WELCOME); }
        }
        break;
    case SYSHOST_SETUP_PG_PICK:
        if (!s->cwd[0] && s->now - s->t_roots > 2000000000ull) { int n0 = s->n_roots; list_cwd(s); if (n0 != s->n_roots) s->seq++; }   // a stick plugged in
        break;
    case SYSHOST_SETUP_PG_PROBLEM:
        if (s->problem_path[0] && s->now - s->t_recheck > recheck) {
            s->t_recheck = s->now;
            SuValid v;
            su_validate(s->port, s->problem_path, &v);
            if (!v.problem) { s->valid = v; use_dump(s, &v); }
        }
        if (s->problem == SYSHOST_SETUP_PR_DUMP_GONE && s->page == SYSHOST_SETUP_PG_PROBLEM && atomic_load(&s->scan_done) && s->scan_started) {
            su_scan_join(s);
            // "Find them again": a hit with the recorded build id first, else any supported version
            int pick = -1;
            for (int i = 0; i < s->n_hits; i++) { int sup; su_version_name(s->port, s->hit_bid[i], &sup); if (sup && (pick < 0 || !memcmp(s->hit_bid[i], s->j.build_id, 8))) pick = i; }
            if (pick >= 0) validate_and_go(s, s->hits[pick]);
        }
        break;
    case SYSHOST_SETUP_PG_BUSY:
        if (s->now - s->t_recheck > recheck) {
            s->t_recheck = s->now;
            int fd = su_lock(s->setup_dir);
            if (fd >= 0) {   // the other window is gone: start over as a fresh open would
                s->lock_fd = fd;
                int have = su_journal_read(s->setup_dir, &s->j) == 0;
                Eval e;
                evaluate(s->port, s->setup_dir, &s->j, have, &e);
                snprintf(s->dump, sizeof s->dump, "%s", have ? s->j.dump : "");
                if (e.state == SYSHOST_SETUP_READY) go(s, SYSHOST_SETUP_PG_DONE);
                else if (e.state == SYSHOST_SETUP_RESUME) { s->eta.permille = e.permille; go(s, SYSHOST_SETUP_PG_RESUME); }
                else if (e.state == SYSHOST_SETUP_NEED_SETUP) { go(s, SYSHOST_SETUP_PG_WELCOME); su_scan_start(s); }
                else if (e.state == SYSHOST_SETUP_DUMP_GONE) problem(s, SYSHOST_SETUP_PR_DUMP_GONE, s->j.dump);
                else go(s, SYSHOST_SETUP_PG_REVIEW);
            }
        }
        break;
    case SYSHOST_SETUP_PG_RESUME:
        if (s->now - s->t_page > (uint64_t)(s->cfg.resume_ms ? s->cfg.resume_ms : 10000) * 1000000ull) start_build(s);
        break;
    case SYSHOST_SETUP_PG_BUILDING: case SYSHOST_SETUP_PG_CANCEL: case SYSHOST_SETUP_PG_DETAILS:
        if (s->run_started && atomic_load(&s->run_done)) {
            su_run_join(s);
            if (s->quit_after == 1) { s->quit_after = 2; break; }
            if (s->result == 0) {
                if (compute_todo(s) == SYSHOST_SETUP_READY) go(s, SYSHOST_SETUP_PG_DONE);
                else { snprintf(s->fail, sizeof s->fail, "the build reported success but the check still fails"); s->j.run = SU_RUN_FAILED;
                       snprintf(s->j.fail, sizeof s->j.fail, "%s", s->fail); su_journal_write(s->setup_dir, &s->j); go(s, SYSHOST_SETUP_PG_FAILED); }
            } else if (s->result == 2) {
                snprintf(s->msg, sizeof s->msg, "Stopped at %u %%: finished work is kept.", s->eta.permille / 10);
                compute_todo(s);
                go(s, SYSHOST_SETUP_PG_REVIEW);
            } else if (s->result == 3) { snprintf(s->valid.detail, sizeof s->valid.detail, "%s", s->fail); problem(s, SYSHOST_SETUP_PR_NO_BUILDER, NULL); }
            else go(s, SYSHOST_SETUP_PG_FAILED);
        }
        break;
    default: break;
    }
    SyshostSetupView tmp, *v = view ? view : &tmp;   // the caller's struct is this header's: filled whole, size set
    fill_view(s, v);
    (void)seq0;
    if ((int)s->seq != s->n_rows_cache) { log_view(s, v); s->n_rows_cache = (int)s->seq; }
    if (s->quit_after == 2) return SYSHOST_SETUP_T_QUIT;
    if (s->page == SYSHOST_SETUP_PG_DONE) return SYSHOST_SETUP_T_BOOT;
    return SYSHOST_SETUP_T_RUN;
}

void syshost_setup_close(SyshostSetup *s) {
    if (!s) return;
    if (s->run_started) { su_run_cancel(s); su_run_join(s); }
    su_scan_join(s);
    su_unlock(s->lock_fd);
    pthread_mutex_destroy(&s->mu);
    pthread_mutex_destroy(&s->scan_mu);
    free(s->ent);
    free(s->script);
    free(g_rows);
    g_rows = NULL;
    free(s);
}

// H8: the problem page's text for a folder, without an engine (syshost_setup.h)
int syshost_setup_explain(const SyshostSetupPort *p, const char *dump_dir, SyshostSetupView *v) {
    if (!p || !v || p->size < offsetof(SyshostSetupPort, lists) || v->size < sizeof *v) return SYSHOST_SETUP_E_INVALID;
    SyshostSetup *s = calloc(1, sizeof *s);
    if (!s) return SYSHOST_SETUP_E_NO_MEMORY;
    s->port = p;
    const char *d = dump_dir && dump_dir[0] ? dump_dir : NULL;
    if (d) su_validate(p, d, &s->valid);
    else s->valid.problem = SYSHOST_SETUP_PR_NOT_FOUND;
    memset(v, 0, sizeof *v);
    v->size = sizeof *v;
    v->progress_permille = -1;
    v->layout = SYSHOST_SETUP_LAYOUT_FULL;
    const uint32_t pr = s->valid.problem;
    if (pr) {
        s->problem = pr;
        snprintf(s->problem_path, sizeof s->problem_path, "%s", d ? d : "(no folder chosen)");
        v->page = SYSHOST_SETUP_PG_PROBLEM, v->problem = pr;
        problem_text(s, v, 1);
    } else {
        v->page = SYSHOST_SETUP_PG_DONE;
        snprintf(v->title, sizeof v->title, "Game files found");
        body(v, "%.90s", s->valid.root[0] ? s->valid.root : d);
    }
    free(s);
    return (int)pr;
}
