// sys-host setup engine: the build worker. EXEC phases run a child that speaks the progress protocol on a named pipe
// (design 5.2; winand P3: its name is the phase's {progress} argument; a FIFO on POSIX, \\.\pipe\... on Windows);
// CALL phases run the port's function here. Cancel = TERM to the child's process group, KILL after 2 s.
// SPDX-License-Identifier: MIT
#if !defined(_GNU_SOURCE)
#  define _GNU_SOURCE 1
#endif
#include "nxplat_proc.h"     // (shared/plat: child processes, the progress pipe, clocks)
#include "nxplat_fs.h"
#include "nxplat_time.h"
#include "setup_int.h"
#include "nxglue_debug.h"

#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define R_OK_ 0
#define R_FAILED 1
#define R_CANCELLED 2
#define R_NO_BUILDER 3

uint64_t su_mono_ns(void) { return nxplat_now_ns(); }

static void set_progress(SyshostSetup *s, uint64_t done, uint64_t total, const char *step) {
    pthread_mutex_lock(&s->mu);
    if (total) s->p_total = total;
    s->p_done = done <= s->p_total ? done : s->p_total;
    if (step) snprintf(s->step, sizeof s->step, "%s", step);
    pthread_mutex_unlock(&s->mu);
}
static void set_fail(SyshostSetup *s, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void set_fail(SyshostSetup *s, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    pthread_mutex_lock(&s->mu);
    if (!s->fail[0]) vsnprintf(s->fail, sizeof s->fail, fmt, ap);
    pthread_mutex_unlock(&s->mu);
    va_end(ap);
}

// ---- argument expansion
static void expand(SyshostSetup *s, const char *in, const char *builder, const char *lib, const char *progress, char *out, size_t n) {
    size_t o = 0;
    char jobs[16];
    snprintf(jobs, sizeof jobs, "%u", s->jobs);
    while (*in && o + 1 < n) {
        const char *v = NULL;
        size_t skip = 0;
#define KEY(k, val) else if (!strncmp(in, k, sizeof k - 1)) v = (val), skip = sizeof k - 1
        if (0) {}
        KEY("{builder}", builder ? builder : "");
        KEY("{dump}", s->dump);
        KEY("{work}", s->work_dir);
        KEY("{jobs}", jobs);
        KEY("{target}", s->cfg.target ? s->cfg.target : "native");
        KEY("{lib}", lib);
        KEY("{id}", s->port->lib_id ? s->port->lib_id : "");
        KEY("{data}", s->port->data_dir);
        KEY("{progress}", progress);
#undef KEY
        if (v) { o += (size_t)snprintf(out + o, n - o, "%s", v); in += skip; if (o >= n) o = n - 1; }
        else out[o++] = *in++;
    }
    out[o] = 0;
}

// ---- the progress protocol (the named pipe)
// the value of the tab field "<k>=..." (the whole key: "out" never matches "mod_out"); 0 found
static int kvs(const char *line, const char *k, char *out, size_t n) {
    size_t kl = strlen(k);
    out[0] = 0;
    for (const char *p = strchr(line, '\t'); p; p = strchr(p, '\t')) {
        p++;
        if (!strncmp(p, k, kl) && p[kl] == '=') {
            size_t l = strcspn(p + kl + 1, "\t");
            snprintf(out, n, "%.*s", (int)l, p + kl + 1);
            return 0;
        }
    }
    return -1;
}
static uint64_t kv(const char *line, const char *k) {
    char v[32];
    return kvs(line, k, v, sizeof v) == 0 ? strtoull(v, NULL, 10) : 0;
}
static void field(const char *line, int i, char *out, size_t n) {   // the i-th tab field
    const char *p = line;
    for (int k = 0; k < i && p; k++) { p = strchr(p, '\t'); if (p) p++; }
    out[0] = 0;
    if (!p) return;
    size_t l = strcspn(p, "\t");
    snprintf(out, n, "%.*s", (int)l, p);
}
typedef struct { uint64_t tu, tb, du, db; int ver; int ok; } Proto;
static void proto_line(SyshostSetup *s, Proto *P, char *line) {
    char k[16], a[SYSHOST_SETUP_TEXT], b[SYSHOST_SETUP_TEXT];
    field(line, 0, k, sizeof k);
    if (!strcmp(k, "nxp")) { P->ver = atoi(line + 4); return; }
    if (!strcmp(k, "total")) { if (kv(line, "units")) P->tu = kv(line, "units"); if (kv(line, "bytes")) P->tb = kv(line, "bytes"); }
    else if (!strcmp(k, "done")) { P->du = kv(line, "units"); P->db = kv(line, "bytes"); }
    else if (!strcmp(k, "phase")) { field(line, 2, a, sizeof a); set_progress(s, s->p_done, 0, a[0] ? a : NULL); return; }
    else if (!strcmp(k, "step")) { field(line, 1, a, sizeof a); set_progress(s, s->p_done, 0, a); return; }
    else if (!strcmp(k, "note")) { pthread_mutex_lock(&s->mu); field(line, 1, a, sizeof a); field(line, 2, b, sizeof b);
                                   snprintf(s->note, sizeof s->note, "%s %s", a, b); pthread_mutex_unlock(&s->mu); return; }
    else if (!strcmp(k, "log")) { pthread_mutex_lock(&s->mu); field(line, 1, s->logpath, sizeof s->logpath); pthread_mutex_unlock(&s->mu); return; }
    else if (!strcmp(k, "fail")) { field(line, 1, a, sizeof a); field(line, 2, b, sizeof b); set_fail(s, "%s: %s", a, b); return; }
    else if (!strcmp(k, "ok")) { P->ok = 1; return; }
    else if (!strcmp(k, "isa")) {   // the instruction set target: "<triple> <cpu flags>"
        char cpu[SYSHOST_SETUP_TEXT];
        kvs(line, "triple", a, sizeof a), kvs(line, "cpu", cpu, sizeof cpu);
        pthread_mutex_lock(&s->mu);
        snprintf(s->isa, sizeof s->isa, "%s%s%s", a, a[0] && cpu[0] ? " " : "", cpu);
        pthread_mutex_unlock(&s->mu);
        return;
    } else if (!strcmp(k, "code")) {   // the module compiling now and the code sizes so far
        char u[32];
        kvs(line, "module", a, sizeof a), kvs(line, "mod_units", u, sizeof u);
        unsigned d = 0, t = 0;
        if (sscanf(u, "%u/%u", &d, &t) != 2) d = t = 0;
        pthread_mutex_lock(&s->mu);
        snprintf(s->mod, sizeof s->mod, "%s", strcmp(a, "-") ? a : "");
        s->mod_in = kv(line, "mod_in"), s->mod_out = kv(line, "mod_out"), s->code_out = kv(line, "out");
        s->mod_done = d, s->mod_units = t, s->have_code = 1;
        pthread_mutex_unlock(&s->mu);
        return;
    }
    else return;
    // bytes when the tool gives them (the bar is smoother), else units; the count text is in units
    if (P->tb) set_progress(s, P->db, P->tb, NULL);
    else set_progress(s, P->du, P->tu, NULL);
    pthread_mutex_lock(&s->mu);
    s->cnt_done = P->du, s->cnt_total = P->tu;
    pthread_mutex_unlock(&s->mu);
}
static void stop_child(NxplatProc pid, NxplatExit *status) {
    nxplat_proc_stop(pid, false);
    for (int i = 0; i < 200; i++) {   // 2 s
        if (nxplat_proc_wait(pid, false, status) == 1) { nxplat_proc_stop(pid, true); return; }
        nxplat_sleep_ns(10000000);
    }
    nxplat_proc_stop(pid, true);
    nxplat_proc_wait(pid, true, status);
}
static void read_tail(SyshostSetup *s, const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return;
    char ring[SU_LOG_TAIL][SYSHOST_SETUP_TEXT], line[1024];
    int n = 0;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\n")] = 0;
        if (!line[0]) continue;
        snprintf(ring[n % SU_LOG_TAIL], SYSHOST_SETUP_TEXT, "%s", line);
        n++;
    }
    fclose(f);
    pthread_mutex_lock(&s->mu);
    for (int i = 0; i < SU_LOG_TAIL; i++) s->tail[i][0] = 0;
    int first = n > SU_LOG_TAIL ? n - SU_LOG_TAIL : 0;
    for (int i = first; i < n; i++) snprintf(s->tail[i - first], SYSHOST_SETUP_TEXT, "%s", ring[i % SU_LOG_TAIL]);
    pthread_mutex_unlock(&s->mu);
}

// argv[0] with {builder}: the first builder folder where it is executable. 0 found.
int su_find_tool(SyshostSetup *s, const SyshostSetupPhase *ph, char *builder, size_t bn, char *tool, size_t tn) {
    builder[0] = 0;
    if (!ph->argv || !ph->argv[0]) return -1;
    if (!strstr(ph->argv[0], "{builder}")) { expand(s, ph->argv[0], NULL, "", "", tool, tn); return nxplat_fs_can_run(tool) ? 0 : -1; }
    if (!s->cfg.builder_dirs) return -1;
    for (int i = 0; s->cfg.builder_dirs[i]; i++) {
        expand(s, ph->argv[0], s->cfg.builder_dirs[i], "", "", tool, tn);
        if (nxplat_fs_can_run(tool)) { snprintf(builder, bn, "%s", s->cfg.builder_dirs[i]); return 0; }
    }
    return -1;
}

static int run_exec(SyshostSetup *s, const SyshostSetupPhase *ph, int resume) {
    char builder[SU_PATH], tool[SU_PATH], lib[SU_PATH + 8];
    if (su_find_tool(s, ph, builder, sizeof builder, tool, sizeof tool) != 0) {
        set_fail(s, "the build tool is not installed (%s)", ph->argv && ph->argv[0] ? ph->argv[0] : "?");
        return R_NO_BUILDER;
    }
    if (ph->flags & SYSHOST_SETUP_PH_CODE) snprintf(lib, sizeof lib, "%s.new", s->lib);
    else snprintf(lib, sizeof lib, "%s", s->lib);
    su_mkdirs(s->work_dir);
    // the progress pipe, made before the tool starts (its name is the phase's {progress} argument; the tool opens it)
    char pname[SU_PATH + 64];
    intptr_t pf = nxplat_pipe_named(s->work_dir, pname, sizeof pname);
    if (pf == -1) { set_fail(s, "start: can't make the progress pipe in %s: %s", s->work_dir, strerror(errno)); return R_FAILED; }
    enum { MAXA = 64 };
    char *av[MAXA + 1];
    int ac = 0;
    for (int i = 0; ph->argv[i] && ac < MAXA; i++) {
        if (!strcmp(ph->argv[i], "{resume}")) { if (resume) av[ac++] = strdup("--resume"); continue; }
        char b[SU_PATH * 2];
        expand(s, ph->argv[i], builder, lib, pname, b, sizeof b);
        av[ac++] = strdup(b);
    }
    av[ac] = NULL;
    char logp[SU_PATH + 64];
    snprintf(logp, sizeof logp, "%s/%s.log", s->setup_dir, ph->id);
    pthread_mutex_lock(&s->mu);
    snprintf(s->logpath, sizeof s->logpath, "%s", logp);
    pthread_mutex_unlock(&s->mu);
    su_log(s, "[setup] run %s: %s%s (jobs %u)", ph->id, av[0], resume ? " --resume" : "", s->jobs);
    // the tool's own process group (cancel stops all of it), stopped with the app
    NxplatSpawn so = {.log_path = logp, .append_log = true, .new_group = true, .die_with_parent = true, .close_fds = true,
                      .stdin_null = true};
    NxplatProc pid = nxplat_spawn((const char *const *)av, &so);
    int spawn_err = errno;
    for (int i = 0; i < ac; i++) free(av[i]);
    if (!pid) { nxplat_pipe_close(pf), nxplat_pipe_unname(pname); set_fail(s, "start: %s", strerror(spawn_err)); return R_FAILED; }
    Proto P = {0};
    char buf[4096];
    size_t have = 0;
    uint64_t last = su_mono_ns();
    uint64_t quiet_ns = (uint64_t)(s->cfg.quiet_ms ? s->cfg.quiet_ms : 30000) * 1000000ull;
    uint64_t hang_ns = (uint64_t)(s->cfg.hang_ms ? s->cfg.hang_ms : 600000) * 1000000ull;
    NxplatExit status = {0};
    int eof = 0, reaped = 0, rc = -1;
    while (!eof) {
        if (!reaped && atomic_load(&s->cancel)) { stop_child(pid, &status); reaped = 1; rc = R_CANCELLED; break; }
        int pr = nxplat_pipe_wait(pf, reaped ? 0 : 100);
        uint64_t now = su_mono_ns();
        if (pr > 0) {
            long r = nxplat_pipe_read(pf, buf + have, sizeof buf - 1 - have);
            if (r <= 0) { eof = 1; break; }
            have += (size_t)r;
            buf[have] = 0;
            char *nl, *p = buf;
            while ((nl = strchr(p, '\n'))) { *nl = 0; proto_line(s, &P, p); p = nl + 1; }
            have = strlen(p);
            memmove(buf, p, have + 1);
            if (have == sizeof buf - 1) have = 0;   // a line too long: dropped
            last = now;
            s->quiet = 0;
            if (P.ver > 1 && !reaped) { stop_child(pid, &status); reaped = 1; set_fail(s, "the build tool speaks protocol %d, this app knows 1", P.ver); rc = R_FAILED; break; }
        } else if (reaped) {
            break;        // (ended, and what it wrote before that is read)
        } else if (nxplat_proc_wait(pid, false, &status) == 1) {
            reaped = 1;   // (ended without the pipe ending: it never opened it, or a grandchild holds it): drain, then stop
        } else if (now - last > hang_ns) {
            stop_child(pid, &status);
            reaped = 1;
            set_fail(s, "no progress for %llu s: the build tool hangs", (unsigned long long)((now - last) / 1000000000ull));
            rc = R_FAILED;
            break;
        } else s->quiet = now - last > quiet_ns;
    }
    nxplat_pipe_close(pf);
    nxplat_pipe_unname(pname);
    if (!reaped) {
        // the pipe ended: the tool is ending (or a grandchild kept it open: the group is the tool's own)
        nxplat_proc_wait(pid, true, &status);
        if (atomic_load(&s->cancel)) rc = R_CANCELLED;
    }
    if (rc < 0) {
        if (!status.signal) {
            int ec = status.code;
            static const char *const why[] = {"ok", "failed", "cancelled", "a problem with the game files", "the build tool is incomplete",
                                              "the game code did not compile", "the drive is full", "not enough memory",
                                              "this CPU is not supported (below the nxglue floor)"};
            if (ec == 0) rc = R_OK_;
            else if (ec == 2) rc = R_CANCELLED;
            else { set_fail(s, "%s (exit %d)", ec < 9 ? why[ec] : "the build tool failed", ec); rc = ec == 4 ? R_NO_BUILDER : R_FAILED; }
        } else { set_fail(s, "the build tool stopped (signal %d)", status.signal); rc = R_FAILED; }
    }
    if (rc == R_FAILED || rc == R_NO_BUILDER) read_tail(s, s->logpath);
    return rc;
}

static void io_progress(const SyshostSetupIo *io, uint64_t done, uint64_t total, const char *step) { set_progress(io->engine, done, total, step); }
static int io_cancelled(const SyshostSetupIo *io) {
    SyshostSetup *s = io->engine;
    return atomic_load(&s->cancel) || atomic_load(&s->skip);
}
static void io_log(const SyshostSetupIo *io, const char *line) { su_log(io->engine, "[setup] %s", line); }
static void io_detail(const SyshostSetupIo *io, uint32_t row, const char *text) {
    SyshostSetup *s = io->engine;
    if (row >= SYSHOST_SETUP_IO_DETAIL_ROWS) return;
    pthread_mutex_lock(&s->mu);
    snprintf(s->cdetail[row], sizeof s->cdetail[row], "%s", text ? text : "");
    pthread_mutex_unlock(&s->mu);
}

static int run_call(SyshostSetup *s, const SyshostSetupPhase *ph) {
    if (!ph->run) { set_fail(s, "phase %s has no run()", ph->id); return R_FAILED; }
    SyshostSetupIo io = {sizeof io, s, io_progress, io_cancelled, io_log, io_detail};
    char why[160] = "";
    uint32_t r = ph->run(s->port->ctx, &io, why, sizeof why);
    // skipped by the player (SKIPPABLE): done, whatever run() returned; the port finishes the work itself later
    if (!atomic_load(&s->cancel) && atomic_load(&s->skip) && (ph->flags & SYSHOST_SETUP_PH_SKIPPABLE)) {
        su_log(s, "[setup] phase %s: skipped by the player (the game finishes it)", ph->id);
        return R_OK_;
    }
    if (atomic_load(&s->cancel) || r == (uint32_t)SYSHOST_SETUP_E_CANCELLED) return R_CANCELLED;
    if (r != 0) { set_fail(s, "%s", why[0] ? why : "failed"); return R_FAILED; }
    return R_OK_;
}

static void copy_progress(void *ctx, uint64_t done, uint64_t total) { set_progress(ctx, done, total, NULL); }
static int copy_cancelled(void *ctx) { return atomic_load(&((SyshostSetup *)ctx)->cancel); }

static void *run_main(void *arg) {
    SyshostSetup *s = arg;
    const SyshostSetupPort *p = s->port;
    const char *force = nxglue_getenv("NXGLUE_DEBUG_SCRIPT:setup_fail");
    int result = R_OK_;
    s->t_run0 = su_mono_ns();
    // a game-file install the player chose to copy as folders (review page): the copy first, through the same source
    if (s->copy_folders && su_pkg_is_file_install(s->j.dump)) {
        set_progress(s, 0, 0, "Copying the game data as folders");
        su_log(s, "[setup] copy as folders: start (%s)", s->j.dump);
        char why[300] = "";
        uint64_t t0 = su_mono_ns();
        int r = su_pkg_copy(s->j.dump, copy_progress, copy_cancelled, s, why, sizeof why);
        su_log(s, "[setup] copy as folders: %s after %.1f s%s%s", r == 0 ? "done" : r == -2 ? "cancelled" : "FAILED",
               (double)(su_mono_ns() - t0) / 1e9, why[0] ? ": " : "", why);
        pthread_mutex_lock(&s->mu);
        if (r == 0) s->copy_folders = 0;
        else if (r == -2) result = R_CANCELLED;
        else {
            if (!s->fail[0]) snprintf(s->fail, sizeof s->fail, "copy as folders: %s", why);
            s->j.run = SU_RUN_FAILED;
            snprintf(s->j.fail, sizeof s->j.fail, "copy: %s", why);
            snprintf(s->fail_phase, sizeof s->fail_phase, "copy");
            su_journal_write(s->setup_dir, &s->j);
            result = R_FAILED;
        }
        pthread_mutex_unlock(&s->mu);
    }
    for (int k = 0; k < s->n_todo && result == R_OK_; k++) {
        int i = s->todo[k];
        const SyshostSetupPhase *ph = &p->phases[i];
        uint64_t key = su_phase_key(p, (uint32_t)i, s->j.build_id);
        pthread_mutex_lock(&s->mu);
        s->cur = k, s->p_done = 0, s->p_total = 0, s->cnt_done = s->cnt_total = 0, s->t_phase0 = su_mono_ns();
        memset(s->cdetail, 0, sizeof s->cdetail);
        atomic_store(&s->skip, 0);
        snprintf(s->step, sizeof s->step, "%s", ph->label ? ph->label : ph->id);
        char jn[56];
        su_jname(p, (uint32_t)i, s->j.build_id, jn, sizeof jn);
        SuJPhase *q = su_journal_phase(&s->j, jn, 1);
        int resume = q && q->state == SU_PH_PART && q->key == key;
        s->resume_of[k] = resume;
        if (q) q->state = SU_PH_PART, q->key = key;
        su_journal_write(s->setup_dir, &s->j);
        pthread_mutex_unlock(&s->mu);
        su_log(s, "[setup] phase %s: start%s", ph->id, resume ? " (resume)" : "");
        int r;
        if (force && !strcmp(force, ph->id)) { set_fail(s, "forced by NXGLUE_DEBUG_SCRIPT=setup_fail=%s", force); r = R_FAILED; }
        else r = ph->kind == SYSHOST_SETUP_EXEC ? run_exec(s, ph, resume && (ph->flags & SYSHOST_SETUP_PH_RESUMABLE)) : run_call(s, ph);
        double secs = (double)(su_mono_ns() - s->t_phase0) / 1e9;
        pthread_mutex_lock(&s->mu);
        if (r == R_OK_ && (ph->flags & SYSHOST_SETUP_PH_CODE)) {
            char why[160];
            if (su_publish(s->setup_dir, &s->j, s->lib, p->lib_id ? p->lib_id : "", why, sizeof why) != 0) {
                if (!s->fail[0]) snprintf(s->fail, sizeof s->fail, "%s", why);
                r = R_FAILED;
            } else su_lib_prune(p, s->lib);
        }
        q = su_journal_phase(&s->j, jn, 1);
        if (r == R_OK_) {
            if (q) q->state = SU_PH_DONE, q->done = q->total = s->p_total;
            s->eta.actual[k] = secs;
            su_timing_add(s->setup_dir, ph->id, key, s->p_total, secs, s->jobs);
        } else if (q) q->done = s->p_done, q->total = s->p_total;
        if (r == R_FAILED || r == R_NO_BUILDER) {
            s->j.run = SU_RUN_FAILED;   // the in-progress marker is cleared on a reported failure: Retry, not RESUME
            snprintf(s->j.fail, sizeof s->j.fail, "%s: %s", ph->id, s->fail);
            snprintf(s->fail_phase, sizeof s->fail_phase, "%s", ph->id);
        }
        su_journal_write(s->setup_dir, &s->j);
        pthread_mutex_unlock(&s->mu);
        su_log(s, "[setup] phase %s: %s after %.1f s%s%s", ph->id, r == R_OK_ ? "done" : r == R_CANCELLED ? "cancelled" : "FAILED",
               secs, s->fail[0] ? ": " : "", s->fail);
        result = r;
    }
    pthread_mutex_lock(&s->mu);
    if (result == R_OK_) { s->j.run = SU_RUN_IDLE; s->j.fail[0] = 0; su_journal_write(s->setup_dir, &s->j); }
    s->result = result;
    s->cur = -1;
    memset(s->cdetail, 0, sizeof s->cdetail);
    pthread_mutex_unlock(&s->mu);
    atomic_store(&s->skip, 0);
    atomic_store(&s->run_done, 1);
    return NULL;
}

int su_run_start(SyshostSetup *s) {
    su_run_join(s);
    atomic_store(&s->cancel, 0);
    atomic_store(&s->run_done, 0);
    s->fail[0] = s->fail_phase[0] = s->note[0] = 0;
    s->isa[0] = s->mod[0] = 0, s->mod_in = s->mod_out = s->code_out = 0, s->mod_done = s->mod_units = 0, s->have_code = 0;
    for (int i = 0; i < SU_LOG_TAIL; i++) s->tail[i][0] = 0;
    s->result = 0;
    s->cur = -1;
    s->j.run = SU_RUN_ACTIVE;
    s->j.fail[0] = 0;
    if (su_journal_write(s->setup_dir, &s->j) != 0) su_log(s, "[setup] cannot write %s/journal.tsv", s->setup_dir);
    if (pthread_create(&s->run_th, NULL, run_main, s) != 0) { atomic_store(&s->run_done, 1); s->result = R_FAILED; return -1; }
    s->run_started = 1;
    return 0;
}
void su_run_cancel(SyshostSetup *s) { atomic_store(&s->cancel, 1); }
int su_run_skippable(SyshostSetup *s) {
    pthread_mutex_lock(&s->mu);
    int k = s->cur, ok = k >= 0 && k < s->n_todo && (s->port->phases[s->todo[k]].flags & SYSHOST_SETUP_PH_SKIPPABLE) &&
                         s->port->phases[s->todo[k]].kind == SYSHOST_SETUP_CALL;
    pthread_mutex_unlock(&s->mu);
    return ok && !atomic_load(&s->skip) && !atomic_load(&s->cancel);
}
void su_run_skip(SyshostSetup *s) { if (su_run_skippable(s)) atomic_store(&s->skip, 1); }
void su_run_join(SyshostSetup *s) {
    if (!s->run_started) return;
    pthread_join(s->run_th, NULL);
    s->run_started = 0;
}
