// sys-host setup engine: journal, keys, lock, the lib + id pair publish, timings, ETA, ini migration.
// SPDX-License-Identifier: MIT
#if !defined(_GNU_SOURCE)
#  define _GNU_SOURCE 1
#endif
#include "nxplat_fs.h"       // (shared/plat)
#include "setup_int.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

void su_mkdirs(const char *path) {
    char p[SU_PATH];
    snprintf(p, sizeof p, "%s", path);
    for (char *c = p + 1; *c; c++)
        if (*c == '/') { *c = 0; nxplat_fs_mkdir(p); *c = '/'; }
    nxplat_fs_mkdir(p);
}

uint64_t su_fnv(uint64_t h, const void *p, size_t n) {
    const unsigned char *b = p;
    for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 0x100000001b3ull;
    return h;
}

// ---- settings: the port's aggregated lists
static const SetdescItem *find_item(const SyshostSetupPort *p, const char *key, const SetdescList **lo) {
    if (!key || !SYSHOST_HAS(p, SyshostSetupPort, n_lists) || !p->lists) return NULL;
    for (uint32_t l = 0; l < p->n_lists; l++) {
        const SetdescList *L = p->lists[l];
        if (!L || L->version != NXGLUE_ABI) continue;
        for (uint32_t i = 0; i < L->count; i++) {
            const SetdescItem *it = SETDESC_ITEM_AT(L, i);
            if (it->key && !strcmp(it->key, key)) { if (lo) *lo = L; return it; }
        }
    }
    return NULL;
}
// 0 found (v and text filled), -1 not there (v = 1: "on", text "")
int su_setting(const SyshostSetupPort *p, const char *key, int32_t *v, char *text, size_t n) {
    const SetdescList *L = NULL;
    const SetdescItem *it = find_item(p, key, &L);
    if (text && n) text[0] = 0;
    *v = 1;
    if (!it) return -1;
    *v = it->def;
    if (L->get) L->get(L->ctx, it->id, v);
    if (text && n && L->get_text) L->get_text(L->ctx, it->id, text, (uint32_t)n);
    return 0;
}
int su_phase_needed(const SyshostSetupPort *p, uint32_t i) {
    const SyshostSetupPhase *ph = &p->phases[i];
    if (ph->needed && !ph->needed(p->ctx)) return 0;
    if ((ph->flags & SYSHOST_SETUP_PH_OPTIONAL) && ph->setting) {
        int32_t v;
        su_setting(p, ph->setting, &v, NULL, 0);
        if (!v) return 0;
    }
    return 1;
}
// A phase's input key: what it was built from. Only inputs that change its output: the dump's build id, the GAMELIB_ID
// for the code phase (derived by the builder from code inputs only), the value of the setting that feeds it.
uint64_t su_phase_key(const SyshostSetupPort *p, uint32_t i, const uint8_t bid[8]) {
    const SyshostSetupPhase *ph = &p->phases[i];
    uint64_t h = 0xcbf29ce484222325ull;
    h = su_fnv(h, ph->id, strlen(ph->id) + 1);
    h = su_fnv(h, bid, 8);
    if ((ph->flags & SYSHOST_SETUP_PH_CODE) && p->lib_id) h = su_fnv(h, p->lib_id, strlen(p->lib_id) + 1);
    if (ph->setting) {
        int32_t v;
        char t[64];
        su_setting(p, ph->setting, &v, t, sizeof t);
        h = su_fnv(h, &v, sizeof v);
    }
    return h;
}

// ---- journal
static void hex8(const uint8_t b[8], char out[17]) { for (int i = 0; i < 8; i++) sprintf(out + 2 * i, "%02x", b[i]); }
static int unhex8(const char *s, uint8_t b[8]) {
    for (int i = 0; i < 8; i++) { unsigned x; if (sscanf(s + 2 * i, "%2x", &x) != 1) return -1; b[i] = (uint8_t)x; }
    return 0;
}
SuJPhase *su_journal_phase(SuJournal *j, const char *id, int add) {
    for (int i = 0; i < j->n; i++) if (!strcmp(j->ph[i].id, id)) return &j->ph[i];
    if (!add || j->n >= SU_MAX_JPHASES) return NULL;
    SuJPhase *q = &j->ph[j->n++];
    memset(q, 0, sizeof *q);
    snprintf(q->id, sizeof q->id, "%s", id);
    return q;
}
const char *su_jname(const SyshostSetupPort *p, uint32_t i, const uint8_t bid[8], char *buf, size_t n) {
    if (p->expect.n_build_ids <= 1) { snprintf(buf, n, "%s", p->phases[i].id); return buf; }
    char b[17];
    hex8(bid, b);
    snprintf(buf, n, "%.30s@%s", p->phases[i].id, b);
    return buf;
}
int su_journal_read(const char *dir, SuJournal *j) {
    memset(j, 0, sizeof *j);
    char p[SU_PATH + 32], line[SU_PATH + 128];
    snprintf(p, sizeof p, "%s/journal.tsv", dir);
    FILE *f = fopen(p, "r");
    if (!f) return -1;
    int ok = 0;
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\n")] = 0;
        char *tab = strchr(line, '\t');
        if (!tab) continue;
        *tab = 0;
        const char *k = line, *v = tab + 1;
        if (!strcmp(k, "nxsetup")) ok = atoi(v) == 1;
        else if (!strcmp(k, "dump")) snprintf(j->dump, sizeof j->dump, "%s", v);
        else if (!strcmp(k, "build_id")) j->have_build_id = unhex8(v, j->build_id) == 0;
        else if (!strcmp(k, "lib_id")) snprintf(j->lib_id, sizeof j->lib_id, "%s", v);
        else if (!strcmp(k, "run")) j->run = !strcmp(v, "active") ? SU_RUN_ACTIVE : !strcmp(v, "failed") ? SU_RUN_FAILED : SU_RUN_IDLE;
        else if (!strcmp(k, "fail")) snprintf(j->fail, sizeof j->fail, "%s", v);
        else if (!strcmp(k, "publish")) snprintf(j->publish, sizeof j->publish, "%s", v);
        else if (!strcmp(k, "phase")) {
            char id[56], st[8];
            unsigned long long key, d, t;
            if (sscanf(v, "%55[^\t]\t%7[^\t]\t%llx\t%llu\t%llu", id, st, &key, &d, &t) != 5) continue;
            SuJPhase *q = su_journal_phase(j, id, 1);
            if (!q) continue;
            // "running" in the file: the process died mid-phase -> part
            q->state = !strcmp(st, "done") ? SU_PH_DONE : !strcmp(st, "todo") ? SU_PH_TODO : SU_PH_PART;
            q->key = key, q->done = d, q->total = t;
        }
    }
    fclose(f);
    return ok ? 0 : -1;
}
int su_journal_write(const char *dir, const SuJournal *j) {
    char p[SU_PATH + 32], t[SU_PATH + 40];
    snprintf(p, sizeof p, "%s/journal.tsv", dir);
    snprintf(t, sizeof t, "%s/journal.tsv.tmp", dir);
    FILE *f = fopen(t, "w");
    if (!f) return -1;
    char b[17];
    fprintf(f, "nxsetup\t1\n");
    if (j->dump[0]) fprintf(f, "dump\t%s\n", j->dump);
    if (j->have_build_id) { hex8(j->build_id, b); fprintf(f, "build_id\t%s\n", b); }
    if (j->lib_id[0]) fprintf(f, "lib_id\t%s\n", j->lib_id);
    fprintf(f, "run\t%s\n", j->run == SU_RUN_ACTIVE ? "active" : j->run == SU_RUN_FAILED ? "failed" : "idle");
    if (j->fail[0]) fprintf(f, "fail\t%s\n", j->fail);
    if (j->publish[0]) fprintf(f, "publish\t%s\n", j->publish);
    for (int i = 0; i < j->n; i++) {
        const SuJPhase *q = &j->ph[i];
        fprintf(f, "phase\t%s\t%s\t%016llx\t%llu\t%llu\n", q->id,
                q->state == SU_PH_DONE ? "done" : q->state == SU_PH_TODO ? "todo" : "running",
                (unsigned long long)q->key, (unsigned long long)q->done, (unsigned long long)q->total);
    }
    fflush(f);
    nxplat_fs_sync(fileno(f));
    int bad = ferror(f);
    fclose(f);
    if (bad || nxplat_fs_rename_replace(t, p) != 0) { unlink(t); return -1; }
    nxplat_fs_sync_dir(dir);
    return 0;
}

// ---- the library + id pair
int su_read_id(const char *lib, char *out, size_t n) {
    char p[SU_PATH + 8];
    snprintf(p, sizeof p, "%s.id", lib);
    FILE *f = fopen(p, "r");
    if (!f) return -1;
    if (!fgets(out, (int)n, f)) out[0] = 0;
    fclose(f);
    out[strcspn(out, "\r\n")] = 0;
    return 0;
}
int su_lib_ready(const char *lib, const char *lib_id) {
    struct stat st;
    char id[128];
    if (stat(lib, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size == 0) return 0;
    if (su_read_id(lib, id, sizeof id) != 0) return 0;
    return lib_id ? !strcmp(id, lib_id) : 1;
}
void su_lib_for(const SyshostSetupPort *p, const uint8_t bid[8], char *out, size_t n) {
    snprintf(out, n, "%s", p->lib_path ? p->lib_path : "");
    if (p->expect.n_build_ids <= 1 || !p->lib_path) return;
    // more than one version: <stem>-<build id><ext> (each version keeps its own library)
    const char *slash = strrchr(p->lib_path, '/'), *dot = strrchr(p->lib_path, '.');
    if (dot && slash && dot < slash) dot = NULL;
    size_t stem = dot ? (size_t)(dot - p->lib_path) : strlen(p->lib_path);
    char b[17];
    hex8(bid, b);
    snprintf(out, n, "%.*s-%s%s", (int)stem, p->lib_path, b, dot ? dot : "");
}
void su_lib_prune(const SyshostSetupPort *p, const char *keep) {
    if (p->expect.n_build_ids <= 1 || !p->lib_path) return;
    char dir[SU_PATH], other[SU_PATH] = "", path[SU_PATH + 300];
    snprintf(dir, sizeof dir, "%s", p->lib_path);
    char *sl = strrchr(dir, '/');
    if (!sl) return;
    *sl = 0;
    time_t best = 0;
    // the newest other version stays (the last-good of the version the player switched from); older ones go
    for (int pass = 0; pass < 2; pass++) {
        for (uint32_t i = 0; i < p->expect.n_build_ids; i++) {
            char lib[SU_PATH];
            su_lib_for(p, p->expect.build_ids[i], lib, sizeof lib);
            if (!strcmp(lib, keep)) continue;
            struct stat st;
            if (stat(lib, &st) != 0) continue;
            if (pass == 0) { if (st.st_mtime >= best) best = st.st_mtime, snprintf(other, sizeof other, "%s", lib); }
            else if (strcmp(lib, other)) { unlink(lib); snprintf(path, sizeof path, "%s.id", lib); unlink(path); }
        }
    }
}
// The tool wrote <lib>.new and <lib>.new.id. Journal the pair, rename the library, then the id (the commit mark).
int su_publish(const char *dir, SuJournal *j, const char *lib, const char *lib_id, char *why, size_t n) {
    char nl[SU_PATH + 8], ni[SU_PATH + 16], fi[SU_PATH + 8], id[128];
    snprintf(nl, sizeof nl, "%s.new", lib);
    snprintf(ni, sizeof ni, "%s.new.id", lib);
    snprintf(fi, sizeof fi, "%s.id", lib);
    if (!su_lib_ready(nl, NULL)) { snprintf(why, n, "the build tool reported success but wrote no library and id"); return -1; }
    su_read_id(nl, id, sizeof id);
    if (strcmp(id, lib_id)) { snprintf(why, n, "the new library has id %s, this app needs %s", id, lib_id); return -1; }
    snprintf(j->publish, sizeof j->publish, "%s", lib);
    if (su_journal_write(dir, j) != 0) { snprintf(why, n, "cannot write the setup journal"); return -1; }
    if (nxplat_fs_rename_replace(nl, lib) != 0 || nxplat_fs_rename_replace(ni, fi) != 0) { snprintf(why, n, "cannot rename the new library: %s", strerror(errno)); return -1; }
    snprintf(j->lib_id, sizeof j->lib_id, "%s", lib_id);
    j->publish[0] = 0;
    return su_journal_write(dir, j);
}
// At start: finish or undo a pair transaction a crash cut (roll forward when the new id matches, else roll back).
void su_recover_publish(const char *dir, SuJournal *j, const char *lib_id) {
    if (!j->publish[0]) return;
    char nl[SU_PATH + 8], ni[SU_PATH + 16], fi[SU_PATH + 8], id[128] = "";
    snprintf(nl, sizeof nl, "%s.new", j->publish);
    snprintf(ni, sizeof ni, "%s.new.id", j->publish);
    snprintf(fi, sizeof fi, "%s.id", j->publish);
    struct stat st;
    int have_id = su_read_id(nl, id, sizeof id) == 0;
    if (have_id && lib_id && !strcmp(id, lib_id)) {
        if (stat(nl, &st) == 0) nxplat_fs_rename_replace(nl, j->publish);
        nxplat_fs_rename_replace(ni, fi);
        snprintf(j->lib_id, sizeof j->lib_id, "%s", lib_id);
    } else if (!have_id && stat(nl, &st) != 0) {
        // both renamed already: the pair is in place (su_lib_ready decides)
    } else {
        unlink(nl);
        unlink(ni);
    }
    j->publish[0] = 0;
    su_journal_write(dir, j);
}

// ---- the setup lock (one engine per data folder)
int su_lock(const char *dir) {
    char p[SU_PATH + 8];
    snprintf(p, sizeof p, "%s/lock", dir);
    int fd = open(p, O_RDWR | O_CREAT | NXPLAT_O_NOINHERIT, 0644);
    if (fd < 0) return -1;
    if (nxplat_fs_lock(fd, true, false) != 0) { close(fd); return -1; }
    return fd;
}
void su_unlock(int fd) { if (fd >= 0) { nxplat_fs_unlock(fd); close(fd); } }

// ---- timings (local only: nothing is sent anywhere)
double su_timing_lookup(const char *dir, const char *phase, uint64_t key) {
    char p[SU_PATH + 32], line[256];
    snprintf(p, sizeof p, "%s/timings.tsv", dir);
    FILE *f = fopen(p, "r");
    if (!f) return 0;
    double exact = 0, any = 0;
    while (fgets(line, sizeof line, f)) {
        char ph[32];
        unsigned long long k, w;
        double sec;
        unsigned jobs;
        if (sscanf(line, "%31[^\t]\t%llx\t%llu\t%lf\t%u", ph, &k, &w, &sec, &jobs) != 5 || strcmp(ph, phase)) continue;
        any = sec;
        if (k == key) exact = sec;
    }
    fclose(f);
    return exact > 0 ? exact : any;
}
void su_timing_add(const char *dir, const char *phase, uint64_t key, uint64_t work, double secs, uint32_t jobs) {
    char p[SU_PATH + 32];
    snprintf(p, sizeof p, "%s/timings.tsv", dir);
    FILE *f = fopen(p, "a");
    if (!f) return;
    fprintf(f, "%s\t%016llx\t%llu\t%.1f\t%u\n", phase, (unsigned long long)key, (unsigned long long)work, secs, jobs);
    fclose(f);
}

// ---- ETA (design 5.4): weights = expected seconds; the bar never moves backwards
void su_eta_reset(SuEta *e) {
    uint32_t n = e->n;
    double ex[SU_MAX_PHASES];
    memcpy(ex, e->expect, sizeof ex);
    int rough = e->rough;
    memset(e, 0, sizeof *e);
    e->n = n, e->rough = rough, e->cur = -1;
    memcpy(e->expect, ex, sizeof ex);
}
void su_eta_sample(SuEta *e, double t_run, double t_phase, double f) {
    if (f < 0) f = 0;
    if (f > 1) f = 1;
    if (e->cur < 0) return;
    if (t_phase < e->last_t || f < e->last_f) { e->last_t = t_phase, e->last_f = f; }   // new phase or total grew
    double dt = t_phase - e->last_t;
    if (dt >= 0.25) {
        double r = (f - e->last_f) / dt, a = dt / 30.0;
        if (a > 1) a = 1;
        e->rate = e->rate > 0 ? e->rate + a * (r - e->rate) : r;
        e->last_t = t_phase, e->last_f = f;
    }
    e->frac[e->cur] = f > e->frac[e->cur] ? f : e->frac[e->cur];
    e->t_run = t_run, e->t_phase = t_phase;
}
uint32_t su_eta_permille(SuEta *e) {
    double w = 0, d = 0;
    for (uint32_t i = 0; i < e->n; i++) { w += e->expect[i]; d += e->expect[i] * e->frac[i]; }
    uint32_t pm = w > 0 ? (uint32_t)(1000.0 * d / w) : 0;
    if (pm > 1000) pm = 1000;
    if (pm > e->permille) e->permille = pm;
    return e->permille;
}
double su_eta_left(const SuEta *e) {
    if (e->cur < 0 || e->t_run < 20.0 || e->permille < 40) return -1;
    double f = e->frac[e->cur], left;
    if (e->rate > 1e-9) left = (1.0 - f) / e->rate;
    else left = e->expect[e->cur] * (1.0 - f);
    // later phases: expected seconds times the speed factor of the phases already done in this run
    double ex = 0, ac = 0;
    for (int i = 0; i < e->cur; i++) if (e->actual[i] > 0) ex += e->expect[i], ac += e->actual[i];
    double speed = ex > 0 ? ac / ex : 1.0;
    for (uint32_t i = (uint32_t)e->cur + 1; i < e->n; i++) left += e->expect[i] * speed;
    return left;
}
void su_eta_text(const SuEta *e, char *out, size_t n) {
    double l = su_eta_left(e);
    if (l < 0) out[0] = 0;
    else if (l < 60) snprintf(out, n, "less than a minute left");
    else snprintf(out, n, "about %d min left", (int)ceil(l / 60.0));
}

// ---- ini migration with markers
typedef struct { char **l; int n, cap; } Lines;
static void push(Lines *L, const char *s) {
    if (L->n == L->cap) { L->cap = L->cap ? 2 * L->cap : 64; L->l = realloc(L->l, sizeof(char *) * (size_t)L->cap); }
    L->l[L->n++] = strdup(s);
}
static void trim(char *s) { s[strcspn(s, "\r\n")] = 0; }
// index of `key` in [section] (-1 none); sec_end: the line after the section's last line (or -1: no section)
static int ini_find(Lines *L, const char *sec, const char *key, int *sec_end) {
    int in = 0, hit = -1;
    *sec_end = -1;
    size_t kl = key ? strlen(key) : 0;
    for (int i = 0; i < L->n; i++) {
        const char *s = L->l[i];
        while (*s == ' ' || *s == '\t') s++;
        if (*s == '[') {
            char name[128];
            if (sscanf(s, "[%127[^]]]", name) == 1) in = !strcmp(name, sec);
            if (in) *sec_end = i + 1;
            continue;
        }
        if (!in) continue;
        *sec_end = i + 1;
        if (key && !strncmp(s, key, kl) && (s[kl] == '=' || s[kl] == ' ' || s[kl] == '\t')) hit = i;
    }
    return hit;
}
static void ins(Lines *L, int at, const char *s) {
    push(L, s);
    char *t = L->l[L->n - 1];
    memmove(&L->l[at + 1], &L->l[at], sizeof(char *) * (size_t)(L->n - 1 - at));
    L->l[at] = t;
}
static void del(Lines *L, int at) {
    free(L->l[at]);
    memmove(&L->l[at], &L->l[at + 1], sizeof(char *) * (size_t)(L->n - 1 - at));
    L->n--;
}
static void ini_set(Lines *L, const char *sec, const char *key, const char *val) {
    int end, i = ini_find(L, sec, key, &end);
    char b[1024];
    snprintf(b, sizeof b, "%s=%s", key, val);
    if (i >= 0) { free(L->l[i]); L->l[i] = strdup(b); return; }
    if (end < 0) { char h[160]; snprintf(h, sizeof h, "[%s]", sec); push(L, h); end = L->n; }
    ins(L, end, b);
}
// The ini written whole: a temp file, flushed to disk, then renamed over it (a power loss leaves the old or the new
// file, never an empty one). 0 or -1.
static int write_lines_atomic(const char *ini, const Lines *L) {
    char tmp[SU_PATH + 8];
    snprintf(tmp, sizeof tmp, "%s.tmp", ini);
    FILE *o = fopen(tmp, "w");
    if (!o) return -1;
    for (int i = 0; i < L->n; i++) fprintf(o, "%s\n", L->l[i]);
    int bad = fflush(o) != 0 || ferror(o);
    bad |= nxplat_fs_sync(fileno(o)) != 0;
    bad |= fclose(o) != 0;
    if (bad || nxplat_fs_rename_replace(tmp, ini) != 0) { remove(tmp); return -1; }
    return 0;
}
int syshost_setup_migrate(const char *ini, const SyshostSetupMigration *m, uint32_t n, void *ctx) {
    if (!ini || (n && !m)) return SYSHOST_SETUP_E_INVALID;
    Lines L = {0};
    char line[1024];
    FILE *f = fopen(ini, "r");
    int fresh = !f, ran = 0;
    if (f) { while (fgets(line, sizeof line, f)) { trim(line); push(&L, line); } fclose(f); }
    for (uint32_t k = 0; k < n; k++) {
        int end;
        if (!m[k].name) continue;
        if (ini_find(&L, "migrated", m[k].name, &end) >= 0) continue;
        int ok = 1;
        if (!fresh) {
            if (m[k].kind == SYSHOST_SETUP_MIG_RENAME || m[k].kind == SYSHOST_SETUP_MIG_DROP) {
                int i = m[k].section && m[k].from ? ini_find(&L, m[k].section, m[k].from, &end) : -1;
                if (i >= 0) {
                    char *eq = strchr(L.l[i], '=');
                    char val[1024];
                    snprintf(val, sizeof val, "%s", eq ? eq + 1 : "");
                    del(&L, i);
                    if (m[k].kind == SYSHOST_SETUP_MIG_RENAME && m[k].to && ini_find(&L, m[k].section, m[k].to, &end) < 0)
                        ini_set(&L, m[k].section, m[k].to, val);
                }
            } else if (m[k].kind == SYSHOST_SETUP_MIG_CALL && m[k].fn) {
                // the port edits the file itself: write ours first (temp + rename: review F11, 11-21), read it back after;
                // when ours cannot be written the step is not run (it runs at the next start)
                FILE *o;
                if (write_lines_atomic(ini, &L) != 0) ok = 0;
                else {
                    ok = m[k].fn(ctx, ini) == 0;
                    for (int i = 0; i < L.n; i++) free(L.l[i]);
                    L.n = 0;
                    if ((o = fopen(ini, "r"))) { while (fgets(line, sizeof line, o)) { trim(line); push(&L, line); } fclose(o); }
                }
            } else ok = 0;
            if (ok) ran++;
        }
        if (ok) ini_set(&L, "migrated", m[k].name, "1");
    }
    int rc = write_lines_atomic(ini, &L) == 0 ? ran : SYSHOST_SETUP_E_INVALID;
    for (int i = 0; i < L.n; i++) free(L.l[i]);
    free(L.l);
    return rc;
}
