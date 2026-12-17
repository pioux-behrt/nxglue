// src/front/setup_int.h: the setup engine's private state (white-box tests include it). SPDX-License-Identifier: MIT
#ifndef SYSHOST_SETUP_INT_H
#define SYSHOST_SETUP_INT_H
// paths and page text are cut to their fields on purpose (snprintf everywhere): no truncation warnings
#if defined(__GNUC__) && !defined(__clang__)
#  pragma GCC diagnostic ignored "-Wformat-truncation"
#endif
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include "syshost.h"
#include "syshost_setup.h"

#define SU_PATH 512
#define SU_MAX_PHASES 16
#define SU_MAX_JPHASES 48
#define SU_MAX_HITS 8
#define SU_MAX_ROOTS 32
#define SU_MAX_OPTS 6
#define SU_LOG_TAIL 3

// ---- journal (<data>/setup/journal.tsv)
#define SU_PH_TODO 0
#define SU_PH_PART 1
#define SU_PH_DONE 2
#define SU_RUN_IDLE 0
#define SU_RUN_ACTIVE 1     // the in-progress marker: kept on cancel and crash (next launch: RESUME)
#define SU_RUN_FAILED 2     // cleared to this on a reported failure (next launch: FAILED with Retry, not RESUME)
typedef struct SuJPhase {
    char id[56];
    int state;
    uint64_t key, done, total;
} SuJPhase;
typedef struct SuJournal {
    char dump[SU_PATH];
    uint8_t build_id[8];
    int have_build_id;
    char lib_id[80];        // the id of the last published code
    int run;
    char fail[160];
    char publish[SU_PATH];  // a lib + id pair transaction in flight ("" none)
    SuJPhase ph[SU_MAX_JPHASES];
    int n;
} SuJournal;
int su_journal_read(const char *setup_dir, SuJournal *j);    // 0 ok, -1 none
int su_journal_write(const char *setup_dir, const SuJournal *j);
SuJPhase *su_journal_phase(SuJournal *j, const char *id, int add);
// the journal name of phase i: its id, plus "@<build id>" when the port accepts several versions (each keeps its state)
const char *su_jname(const SyshostSetupPort *p, uint32_t i, const uint8_t bid[8], char *buf, size_t n);
void su_recover_publish(const char *setup_dir, SuJournal *j, const char *lib_id);
int su_publish(const char *setup_dir, SuJournal *j, const char *lib, const char *lib_id, char *why, size_t n);
int su_lib_ready(const char *lib, const char *lib_id);       // lib exists and <lib>.id holds lib_id
int su_read_id(const char *lib, char *out, size_t n);        // <lib>.id; -1 none
void su_lib_for(const SyshostSetupPort *p, const uint8_t bid[8], char *out, size_t n);
void su_lib_prune(const SyshostSetupPort *p, const char *keep);   // per-version mode: keep this + one more
uint64_t su_fnv(uint64_t h, const void *p, size_t n);
uint64_t su_phase_key(const SyshostSetupPort *p, uint32_t i, const uint8_t bid[8]);
int su_setting(const SyshostSetupPort *p, const char *key, int32_t *v, char *text, size_t n);
int su_phase_needed(const SyshostSetupPort *p, uint32_t i);
int su_lock(const char *setup_dir);            // fd, or -1 when another process holds it
void su_unlock(int fd);
void su_mkdirs(const char *path);

// ---- timings (<data>/setup/timings.tsv) and the ETA
double su_timing_lookup(const char *setup_dir, const char *phase, uint64_t key);   // seconds, 0 none
void su_timing_add(const char *setup_dir, const char *phase, uint64_t key, uint64_t work, double secs, uint32_t jobs);
typedef struct SuEta {
    uint32_t n;
    double expect[SU_MAX_PHASES];   // expected seconds per shown phase
    double frac[SU_MAX_PHASES];     // 0..1
    double actual[SU_MAX_PHASES];   // seconds taken (done phases)
    int cur;                        // the running phase (index into the shown list), -1 none
    double t_run, t_phase;          // seconds since the run / the phase started
    double rate, last_f, last_t;    // EWMA of the current phase's fraction per second
    uint32_t permille;              // never moves backwards
    int rough;                      // only hint seconds behind the estimate
} SuEta;
void su_eta_reset(SuEta *e);
void su_eta_sample(SuEta *e, double t_run, double t_phase, double f);
uint32_t su_eta_permille(SuEta *e);
double su_eta_left(const SuEta *e);   // seconds; < 0: not shown yet
void su_eta_text(const SuEta *e, char *out, size_t n);

// ---- device facts, roots, browser, validation, scan
typedef struct SuFacts {
    uint32_t cores, has_fan;
    uint64_t mem_mb, disk_free;
    int32_t temp_c;
} SuFacts;
void su_facts(const SyshostSetupCfg *cfg, const char *data_dir, SuFacts *f);
uint32_t su_jobs(const SuFacts *f, int mode, uint32_t job_mb);   // mode 0 auto, 1 quiet, 2 fastest
typedef struct SuRoot { char path[SU_PATH]; char label[64]; int removable; } SuRoot;
int su_roots(const SyshostSetupCfg *cfg, const char *data_dir, SuRoot *out, int cap);
int su_mounts(const char *mountinfo, const char *sys_block, SuRoot *out, int cap);
typedef struct SuEntry { char name[256]; int game; int file; } SuEntry;
// folders (dot folders only when `hidden`), then game-package-looking files (file = 1), sorted; count or -1
int su_list_dir(const char *dir, int hidden, SuEntry **out, int *err);
typedef struct SuValid {
    uint32_t problem;               // 0 ok, SYSHOST_SETUP_PR_*
    char root[SU_PATH];             // the dump folder found (may be below the picked one)
    SyshostDumpReport rep;
    char detail[160];               // "1.3.0", the missing part, the other title id
    char file[SU_PATH];             // a game FILE was picked (setup_pkg.c): it ("" a folder)
    char hint[400];                 // one more line for the page (the plug-in's reason, the update used)
} SuValid;
void su_validate(const SyshostSetupPort *p, const char *path, SuValid *v);   // a regular file: su_pkg_validate
// ---- game files through a game-data plug-in (setup_pkg.c)
void su_pkg_dir(const SyshostSetupPort *p, char *out, size_t n);   // <data dir>/gamefile: the game folder it makes
int su_pkg_plugins(const char *data_dir);                           // how many game-data plug-ins are installed
void su_pkg_validate(const SyshostSetupPort *p, const char *file, SuValid *v);   // choose, write the game folder, check it
void su_pkg_peek(const SyshostSetupPort *p, const char *file, SuValid *v);       // the same, writing nothing (scan)
int su_pkg_hw_aes(void);                                            // the CPU has AES instructions
int su_pkg_is_file_install(const char *dump);                       // dump's gamedata.src names a plug-in
int su_pkg_copy(const char *dump, void (*progress)(void *, uint64_t, uint64_t), int (*cancelled)(void *), void *ctx,
                char *why, size_t wn);                              // copy as folders: 0 ok, -1 error, -2 cancelled
const char *su_version_name(const SyshostSetupPort *p, const uint8_t bid[8], int *supported);

// ---- the engine
typedef struct SuOpt { const SetdescList *list; const SetdescItem *it; int32_t v; } SuOpt;
typedef struct SuStep { uint32_t ms; char act[SU_PATH]; } SuStep;
struct SyshostSetup {
    const SyshostSetupPort *port;
    SyshostSetupCfg cfg;
    SyshostSetupFacts facts_copy;
    char setup_dir[SU_PATH], work_dir[SU_PATH], lib[SU_PATH];
    int lock_fd;
    SuJournal j;
    uint32_t page, problem, prev_page, prev_problem;
    // terse / verbose (owner 11-20, burndown row 93): 0 = terse, the default of every session (never saved). The
    // details event (Tab / V / F1, the pad's X outside the picker, L3+R3 / Guide) flips it: review, building, cancel,
    // failed and problem pages draw verbose in place; any other page shows the details page while it is on.
    int verbose;
    int cursor, n_rows_cache;
    uint32_t seq;
    uint64_t now, t_open, t_page, t_recheck;
    char msg[SYSHOST_SETUP_TEXT];       // one line of context on the next page ("No game files found ...")
    char dump[SU_PATH];
    SuValid valid;                      // the last validation (problem pages)
    char problem_path[SU_PATH];
    int updating;                       // this run rebuilds the code for a new app version
    int copy_folders;                   // a game-file install: copy the RomFS as folders first (owner 12-03 I)
    // auto-scan worker
    pthread_t scan_th;
    int scan_started;
    atomic_int scan_done, scan_stop;
    pthread_mutex_t scan_mu;
    int scan_pkg;                       // game-data plug-ins installed: the scan offers files to them
    char hits[SU_MAX_HITS][SU_PATH];
    uint8_t hit_bid[SU_MAX_HITS][8];
    int n_hits;
    int scan_then_found;                // the player asked for the result: go to FOUND when it ends
    // browser
    uint32_t show_hidden;               // the browser lists dot folders
    char cwd[SU_PATH];                  // "" = the roots
    SuRoot roots[SU_MAX_ROOTS];
    int n_roots;
    SuEntry *ent;
    int n_ent, ent_err;
    uint64_t t_roots;
    // options
    SuOpt opt[SU_MAX_OPTS];
    int n_opt;
    // the build worker
    pthread_t run_th;
    int run_started;
    atomic_int run_done, cancel;
    pthread_mutex_t mu;
    int todo[SU_MAX_PHASES], n_todo, resume_of[SU_MAX_PHASES];
    int cur;                            // index into todo, -1 none
    uint64_t p_done, p_total, cnt_done, cnt_total;
    char step[SYSHOST_SETUP_TEXT], note[64], logpath[SU_PATH], fail[160], fail_phase[32];
    char tail[SU_LOG_TAIL][SYSHOST_SETUP_TEXT];
    // the builder's code facts (gamebuild `isa` / `code` lines, CONTRACTS r7): the details view shows them
    char isa[SYSHOST_SETUP_TEXT], mod[32];
    uint64_t mod_in, mod_out, code_out;
    uint32_t mod_done, mod_units;
    int have_code;
    // a CALL phase's own detail rows (SyshostSetupIo.detail, r35); cleared at each phase start
    char cdetail[SYSHOST_SETUP_IO_DETAIL_ROWS][SYSHOST_SETUP_TEXT];
    atomic_int skip;                    // the player skipped the running SKIPPABLE phase (r35)
    int result;                         // 0 ok, 1 failed, 2 cancelled, 3 no builder
    int quiet;
    uint32_t jobs;
    uint64_t t_run0, t_phase0;
    SuEta eta;
    int quit_after;                     // quit asked during the build: T_QUIT once the worker stopped
    // the test script (NXGLUE_DEBUG_SCRIPT=setup_script)
    SuStep *script;
    int n_script, script_pos;
    uint64_t t_step;
};
void su_log(SyshostSetup *s, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
int su_run_start(SyshostSetup *s);              // starts the worker on s->todo; 0 ok
void su_run_cancel(SyshostSetup *s);
void su_run_skip(SyshostSetup *s);              // the running phase is SKIPPABLE: it ends and counts as done
int su_run_skippable(SyshostSetup *s);          // the running phase may be skipped (and is not skipped yet)
int su_find_tool(SyshostSetup *s, const SyshostSetupPhase *ph, char *builder, size_t bn, char *tool, size_t tn);
uint64_t su_mono_ns(void);
void su_run_join(SyshostSetup *s);
void su_scan_start(SyshostSetup *s);
void su_scan_join(SyshostSetup *s);
#endif
