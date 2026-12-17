// tools/sdkbind/sdkdiff_rt.c: the mode-F differential harness (research sdk-hle-design 3.1), emitted by sdkbind
// --keep into the thunks.c of a dual build (sdkbind embeds this file; it is not compiled on its own). Behind the
// knob NXGLUE_DEBUG_TEST=sdkdiff=<families|all> (core/rt sets the slot's skip to NXRT_SDK_DIFF | fuzz << 16 | every), a bound
// row's thunk runs BOTH sides on the call: first the library row against a shadow of guest memory (every byte it
// writes goes to a private copy), then the lifted twin on the real memory. The game keeps the twin's result and
// memory (a mismatch therefore never changes what the game sees: it falls back to the twin by construction). Then
// the result register and every byte the row wrote are compared, plus 16 bytes either side of each written range
// (a twin that writes past what the row wrote). Ranges the row touches that overlap are merged into one shadow range
// (a row that writes overlapping structs piecewise stays comparable). A mismatch logs "[sdkdiff] F mismatch" (the
// first 16 per row, each with the bytes around the first difference). Bit-exact, except the PCM of the rows in sb_tol
// (the codec.opus family only, max 10 LSB per int16 sample by default, nothing else may differ);
// counts come at every power of two and at exit ("[sdkdiff] F summary"). With fuzz > 0 the first compared call of
// a row also runs that many synthetic inputs through both sides (ANY row runs them for EVERY row that has a generator and the knob,
// so a row the game never calls is still compared; hand-written generators below: the util, zlib and image.jpegdec
// rows; an L2 row's live calls are never diffed, its synthetic inputs are), in scratch memory, only where guest
// addresses are host addresses. <PREFIX>_SDKDIFF_OPUS=<file>: recorded Opus streams through the codec.opus rows
// (sb_opus below); <PREFIX>_SDKDIFF_JPEG=<file>: recorded JPEG streams through image.jpegdec (sb_jpeg below).
// sdkbind embeds sb_jpegw.h (the JPEG writer of the image.jpegdec generator) in front of this file.
// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <pthread.h>
#ifndef NXRT_SDK_DIFF
#define NXRT_SDK_DIFF 0x40000000
#endif
typedef struct SbEnv {   // = NxSdkEnv (nx_sdk_row.h)
    uint32_t size;
    void *ctx;
    void *(*g2h)(void *ctx, uint64_t a, uint64_t n, int w);
    void (*os_write)(void *ctx, uint64_t a, uint64_t n);
    void *lib;
} SbEnv;
typedef void (*SbHost)(Cpu *c, const void *env);
typedef void (*SbTwin)(Cpu *c);
typedef struct { uint32_t slot; const char *name; char res; SbHost host; SbTwin twin; } SbRowRef;
static const SbRowRef *sb_row_find(const char *name);   // (sdkbind --keep emits it after the thunks: every bound row)
#ifndef SB_PREFIX
#define SB_PREFIX "NXGLUE"
#endif
#define SB_NSLOT (sizeof nxglue_sdk_slots / sizeof nxglue_sdk_slots[0])
#define SB_REG_MAX 16384
#define SB_REG_BYTES (1u << 20)
#define SB_MARGIN 16
typedef struct { uint64_t a, n; uint8_t *buf; int w, dead, mark; uint8_t pre[2][SB_MARGIN]; int hasm[2]; } SbReg;
// r grows on demand; a merged range's old buffers stay allocated until the call ends (dead = 1): a pointer the row
// still holds stays valid (a write through it is then lost, which can only show as a mismatch, never hide one)
typedef struct { const SbEnv *real; SbReg *r; int nr, cap, bad, last; } SbShadow;
typedef struct { unsigned long calls, compared, mism, uncmp, logged; int fuzzed; } SbCount;
static SbCount sb_count[SB_NSLOT];
static const char *sb_name[SB_NSLOT];

// ---- mode-F gate config: per-row PCM tolerance. The rule everywhere else is bit-exact. The ONE exception is the
// codec.opus family: its rows run libopus 1.5.2 while the guest SDK carries
// 1.1.x. Rule for the PCM output buffer (int16 samples); every other byte the row writes (consumed size, the decoder
// struct), the result register and the margins stay exact. Rows of no other family may be listed without a new owner decision.
//  1. per-sample max |diff| <= `lsb` (10) by default;
//  2. per-stream overrides from a LOCAL tsv (<PREFIX>_SDKDIFF_OPUS_OVERRIDES; game-derived stream names stay out of the
//     repo): stream key, decoder version, max LSB, owner decision ref. An override is void if the version differs from
//     the decoder's (opus_get_version_string, "libopus " and a "-fixed" style suffix ignored);
//  3. global guards over the whole replayed corpus (one <PREFIX>_SDKDIFF_OPUS run): mean |diff| < SB_GUARD_MEAN LSB and
//     the share of samples with |diff| > 1 LSB at most SB_GUARD_SHARE_PPM parts per million. Measured 11-19 (branch
//     build vs the game's 1.1.2): recorded 17 streams (ou5-K) mean 0.085 LSB, 527 ppm (45,843 of 87,004,800 samples);
//     with fuzz (ou5-J) 0.084, 520 ppm; all 577 streams (opusgate) mean 0.0705, 344 ppm (1,130,078 of 3,287,506,560).
//     Cap: mean < 1.0 (12x the largest measured), 1000 ppm (~1.9x the largest measured);
//  4. corrupt packets (the fuzz harness marks them, or either side returns an error): the result register and the output
//     length (sample count) only;
//  5. a stream over its limit without a valid override fails: "F opus STREAM OVER <key>: max, count", one TSV row per
//     stream to <PREFIX>_SDKDIFF_OPUS_FAILS (a reporting tool outside the repository turns it into a review item with an A/B clip pair).
// <PREFIX>_SDKDIFF_OPUS_NAMES=<file>: one stream name per line, in file order (local; without it the key is "#<index>").
// pcm_reg / size_reg: the argument registers of the PCM buffer and its size in bytes (DecodeOpusInterleaved(type*,
// size_t* consumed, int* samples, int16_t* pcm, size_t pcm_size, ...)); cnt_reg: the int* sample count.
#define SB_GUARD_MEAN 1.0
#define SB_GUARD_SHARE_PPM 1000.0
typedef struct { const char *family, *row; int pcm_reg, size_reg, cnt_reg, lsb; const char *why; } SbTol;
static const SbTol sb_tol[] = {
    {"codec.opus", "_ZN2nn5codec21DecodeOpusInterleavedEPNS0_15OpusDecoderTypeEPmPiPsmPKvm", 3, 4, 2, 10, "owner #171"},
};
// what the tolerance let through (and the largest |diff| seen on a tolerated row, within the rule or not)
static unsigned long sb_tol_calls, sb_tol_samples, sb_tol_over, sb_g_n, sb_g_over1, sb_corrupt_calls, sb_streams_over, sb_guard_fail;
static unsigned long long sb_g_sum;
static int sb_tol_max;
// per-thread context of the stream being replayed (key, limit, corrupt mark, per-stream result)
static _Thread_local struct { const char *key; int lsb, corrupt, max; unsigned long over; } sb_tc;
static const SbTol *sb_tol_find(const char *name) {
    for (size_t i = 0; name && i < sizeof sb_tol / sizeof sb_tol[0]; i++) if (!strcmp(sb_tol[i].row, name)) return &sb_tol[i];
    return NULL;
}
// decoder version: libopus' own string unless a test replaces the hook ("libopus " and a "-xxx" suffix dropped by sb_ver_eq)
extern const char *opus_get_version_string(void) __attribute__((weak));
static const char *sb_dec_version_default(void) { return opus_get_version_string ? opus_get_version_string() : "unknown"; }
static const char *(*sb_dec_version)(void) = sb_dec_version_default;
static int sb_ver_eq(const char *want, const char *have) {
    if (!strncmp(want, "libopus ", 8)) want += 8;
    if (!strncmp(have, "libopus ", 8)) have += 8;
    size_t n = strlen(want);
    return n && !strncmp(want, have, n) && (!have[n] || have[n] == '-');
}
typedef struct { char key[160], ver[48], ref[96]; int lsb; } SbOv;
static SbOv *sb_ov;
static size_t sb_nov;
static int sb_ov_load(const char *path) {   // tsv: key, version, max LSB, decision ref ('#' lines and blanks skipped)
    FILE *f = fopen(path, "r");
    char ln[512];
    if (!f) return -1;
    while (fgets(ln, sizeof ln, f)) {
        char *fld[4] = {0, 0, 0, 0}, *p = ln;
        if (ln[0] == '#' || ln[0] == '\n') continue;
        for (int i = 0; i < 4 && p; i++) { fld[i] = p; p = strchr(p, '\t'); if (p) *p++ = 0; }
        if (!fld[2] || !*fld[0]) continue;
        if (fld[3]) fld[3][strcspn(fld[3], "\r\n")] = 0;
        SbOv *n = realloc(sb_ov, (sb_nov + 1) * sizeof *n);
        if (!n) break;
        sb_ov = n;
        SbOv *o = &sb_ov[sb_nov++];
        snprintf(o->key, sizeof o->key, "%s", fld[0]), snprintf(o->ver, sizeof o->ver, "%s", fld[1]);
        snprintf(o->ref, sizeof o->ref, "%s", fld[3] ? fld[3] : ""), o->lsb = atoi(fld[2]);
    }
    fclose(f);
    return 0;
}
// limit of a stream: the override if one names it AND its decoder version is the running one, else the row's default
static int sb_lsb_for(const char *key, const char **ref) {
    int lsb = sb_tol[0].lsb;
    if (ref) *ref = NULL;
    for (size_t i = 0; key && i < sb_nov; i++) {
        if (strcmp(sb_ov[i].key, key)) continue;
        if (!sb_ver_eq(sb_ov[i].ver, sb_dec_version())) {
            fprintf(stderr, "[sdkdiff] F opus: override for %s is void (decoder %s, override for %s): limit %d\n", key, sb_dec_version(), sb_ov[i].ver, lsb);
            continue;
        }
        lsb = sb_ov[i].lsb;
        if (ref) *ref = sb_ov[i].ref;
    }
    return lsb;
}
// the global guards (rule 3): 0 = pass; a failure is counted once (and counts as a mismatch in the F opus total)
static int sb_guard_eval(void) {
    if (!sb_g_n) return 0;
    double mean = (double)sb_g_sum / (double)sb_g_n, ppm = 1e6 * (double)sb_g_over1 / (double)sb_g_n;
    return mean >= SB_GUARD_MEAN || ppm > SB_GUARD_SHARE_PPM;
}
static void sb_tol_line(void) {
    if (sb_tol_calls || sb_tol_over || sb_tol_max || sb_corrupt_calls)
        fprintf(stderr, "[sdkdiff] F tolerance (%s, %s): %lu call(s) with PCM within the limit, %lu sample(s) off, "
                "%lu sample(s) over, max |diff| %d, %lu corrupt call(s) judged by result + length only\n", sb_tol[0].family, sb_tol[0].why,
                sb_tol_calls, sb_tol_samples, sb_tol_over, sb_tol_max, sb_corrupt_calls);
    if (sb_g_n) {
        int bad = sb_guard_eval();
        if (bad && !sb_guard_fail) sb_guard_fail = 1;
        fprintf(stderr, "[sdkdiff] F guards %s: %llu sample(s), mean |diff| %.6f LSB (limit < %.1f), %.1f ppm over 1 LSB (cap %.0f ppm): %s\n",
                sb_tol[0].family, (unsigned long long)sb_g_n, (double)sb_g_sum / (double)sb_g_n, SB_GUARD_MEAN,
                1e6 * (double)sb_g_over1 / (double)sb_g_n, SB_GUARD_SHARE_PPM, bad ? "GUARD FAIL" : "ok");
    }
}
static pthread_mutex_t sb_lock = PTHREAD_MUTEX_INITIALIZER;
static int sb_atexit_done;

static void sb_margins(SbShadow *s, SbReg *r) {   // (the bytes either side, before the twin runs)
    for (int m = 0; m < 2; m++) {
        uint64_t ma = m ? r->a + r->n : r->a - SB_MARGIN;
        const uint8_t *p = s->real->g2h(s->real->ctx, ma, SB_MARGIN, 0);
        r->hasm[m] = p != NULL;
        if (p) memcpy(r->pre[m], p, SB_MARGIN);
    }
}
static SbReg *sb_newreg(SbShadow *s) {
    if (s->nr == s->cap) {
        int nc = s->cap ? s->cap * 2 : 64;
        if (nc > SB_REG_MAX) return NULL;
        SbReg *nr = realloc(s->r, (size_t)nc * sizeof *nr);
        if (!nr) return NULL;
        s->r = nr, s->cap = nc;
    }
    SbReg *r = &s->r[s->nr++];
    memset(r, 0, sizeof *r);
    return r;
}
static void *sb_sh_g2h(void *ctx, uint64_t a, uint64_t n, int w) {
    SbShadow *s = ctx;
    uint64_t lo = a, hi = a + n;
    if (s->last < s->nr) {   // (the common case: the range the row touched last)
        SbReg *r = &s->r[s->last];
        if (!r->dead && a >= r->a && hi <= r->a + r->n) { r->w |= w; return r->buf + (a - r->a); }
    }
    for (int i = 0; i < s->nr; i++) {
        SbReg *r = &s->r[i];
        if (!r->dead && a >= r->a && hi <= r->a + r->n) { r->w |= w; s->last = i; return r->buf + (a - r->a); }
    }
    // the ranges this one overlaps, and the ranges those overlap: one union
    int any = 0, more = 1;
    while (more) {
        more = 0;
        for (int i = 0; i < s->nr; i++) {
            SbReg *r = &s->r[i];
            if (r->dead || r->mark || !(r->a < hi && lo < r->a + r->n)) continue;
            r->mark = 1, any = more = 1;
            if (r->a < lo) lo = r->a;
            if (r->a + r->n > hi) hi = r->a + r->n;
        }
    }
    if (!any && !w) {   // (a read of bytes the row has not written: the real ones; the twin has not run yet)
        return s->real->g2h(s->real->ctx, a, n, 0);
    }
    uint8_t *real = s->real->g2h(s->real->ctx, lo, hi - lo, 0);
    SbReg *r = NULL;
    uint8_t *buf = NULL;
    if (!real || hi - lo > SB_REG_BYTES || !(buf = malloc(hi - lo ? hi - lo : 1)) || !(r = sb_newreg(s))) {
        free(buf);
        for (int i = 0; i < s->nr; i++) s->r[i].mark = 0;
        if (real) s->bad = 1;   // (an unmapped range: NULL to the row, as the real g2h gives; the twin faults the same)
        return NULL;
    }
    memcpy(buf, real, hi - lo);
    r->a = lo, r->n = hi - lo, r->buf = buf, r->w = w;
    for (int i = 0; i < s->nr - 1; i++) {
        SbReg *o = &s->r[i];
        if (!o->mark) continue;
        memcpy(buf + (o->a - lo), o->buf, o->n);   // (the row's bytes so far win over the real ones)
        r->w |= o->w, o->mark = 0, o->dead = 1;
    }
    sb_margins(s, r);
    s->last = s->nr - 1;
    return buf + (a - lo);
}

static void sb_summary_line(uint32_t k) {
    SbCount *n = &sb_count[k];
    fprintf(stderr, "[sdkdiff] F summary %s: %lu call(s), %lu compared, %lu mismatch(es), %lu not comparable\n",
            sb_name[k] ? sb_name[k] : "?", n->calls, n->compared, n->mism, n->uncmp);
}
static void sb_atexit(void) {
    unsigned long c = 0, m = 0, u = 0;
    pthread_mutex_lock(&sb_lock);
    for (uint32_t k = 0; k < SB_NSLOT; k++)
        if (sb_count[k].calls || sb_count[k].compared) { sb_summary_line(k); c += sb_count[k].compared, m += sb_count[k].mism, u += sb_count[k].uncmp; }
    sb_guard_fail = sb_guard_eval();
    fprintf(stderr, "[sdkdiff] F total: %lu compared, %lu mismatch(es), %lu not comparable\n", c, m + sb_guard_fail, u);
    sb_tol_line();
    pthread_mutex_unlock(&sb_lock);
}

static int sb_in_written(const SbShadow *s, uint64_t a) {
    for (int i = 0; i < s->nr; i++) if (!s->r[i].dead && s->r[i].w && a >= s->r[i].a && a < s->r[i].a + s->r[i].n) return 1;
    return 0;
}

// The bytes around the first difference (row side from the shadow, lifted side from real memory).
static void sb_ctx(char *o, size_t on, const uint8_t *row, const uint8_t *lif, uint64_t base, uint64_t n, uint64_t at) {
    uint64_t s0 = at > 8 ? at - 8 : 0, s1 = at + 8 < n ? at + 8 : n;
    int k = snprintf(o, on, " [range %#llx+%#llx; from %#llx row", (unsigned long long)base, (unsigned long long)n, (unsigned long long)(base + s0));
    for (uint64_t i = s0; i < s1 && k > 0 && (size_t)k < on; i++) k += snprintf(o + k, on - k, " %02x", row[i]);
    if (k > 0 && (size_t)k < on) k += snprintf(o + k, on - k, " / lifted");
    for (uint64_t i = s0; i < s1 && k > 0 && (size_t)k < on; i++) k += snprintf(o + k, on - k, " %02x", lif[i]);
    if (k > 0 && (size_t)k < on) snprintf(o + k, on - k, "]");
}

// One call through both sides. h: the Cpu the row runs on (a copy); c: the twin's (the game's) Cpu.
// Returns 0 agree, 1 mismatch, 2 not comparable.
static int sb_both(uint32_t k, char res, Cpu *c, SbHost host, SbTwin twin, int synthetic) {
    const SbEnv *real = nxglue_sdk_slots[k].env;
    SbShadow sh;
    memset(&sh, 0, sizeof sh);
    sh.real = real;
    SbEnv e = *real;
    e.ctx = &sh, e.g2h = sb_sh_g2h, e.os_write = NULL;
    Cpu *h = aligned_alloc(16, sizeof(Cpu));
    if (!h) { twin(c); return 0; }
    memcpy(h, c, sizeof(Cpu));
    uint64_t a0 = c->x[0], a1 = c->x[1], a2 = c->x[2], a3 = c->x[3], ax[8];
    memcpy(ax, c->x, sizeof ax);
    const SbTol *tol = sb_tol_find(sb_name[k]);
    int32_t cnt_pre = 0;
    if (tol) { const void *q = real->g2h(real->ctx, ax[tol->cnt_reg], 4, 0); if (q) memcpy(&cnt_pre, q, 4); }
    host(h, &e);
    twin(c);
    int bad = 0;
    char what[400] = "";
    if (res == 'i' && (uint32_t)h->x[0] != (uint32_t)c->x[0]) bad = 1, snprintf(what, sizeof what, "result %#x, lifted %#x", (uint32_t)h->x[0], (uint32_t)c->x[0]);
    if ((res == 'l' || res == 'p') && h->x[0] != c->x[0]) bad = 1, snprintf(what, sizeof what, "result %#llx, lifted %#llx", (unsigned long long)h->x[0], (unsigned long long)c->x[0]);
    if ((res == 'f' && (uint32_t)h->v[0] != (uint32_t)c->v[0]) || (res == 'd' && (uint64_t)h->v[0] != (uint64_t)c->v[0])) bad = 1, snprintf(what, sizeof what, "v0 differs");
    // a tolerated row (sb_tol): PCM samples within lsb pass; the first sample over it is the mismatch, but the scan of
    // the PCM goes on so the largest |diff| of the call is known (the report states it)
    uint64_t tp = tol ? ax[tol->pcm_reg] : 0, tn = tol ? ax[tol->size_reg] : 0;
    unsigned long t_samp = 0, t_over = 0, t_n = 0, t_over1 = 0;
    unsigned long long t_sum = 0;
    int t_max = 0, lim = tol ? (sb_tc.key ? sb_tc.lsb : tol->lsb) : 0;
    // corrupt input (rule 4: the harness marks it, or either side returned an error): result register and the
    // sample count only, nothing else is compared
    int corrupt = tol && !bad && (sb_tc.corrupt || (uint32_t)h->x[0] || (uint32_t)c->x[0]);
    if (corrupt) {
        int32_t rc = cnt_pre, lc = cnt_pre;
        for (int i = 0; i < sh.nr; i++) {
            SbReg *r = &sh.r[i];
            if (r->dead || !r->w || ax[tol->cnt_reg] < r->a || ax[tol->cnt_reg] + 4 > r->a + r->n) continue;
            memcpy(&rc, r->buf + (ax[tol->cnt_reg] - r->a), 4);
        }
        const void *q = real->g2h(real->ctx, ax[tol->cnt_reg], 4, 0);
        if (q) memcpy(&lc, q, 4);
        if (rc != lc) bad = 1, snprintf(what, sizeof what, "corrupt input: sample count row %d, lifted %d", rc, lc);
    }
    for (int i = 0; i < sh.nr && !bad && !corrupt; i++) {
        SbReg *r = &sh.r[i];
        if (r->dead) continue;
        const uint8_t *now = real->g2h(real->ctx, r->a, r->n, 0);
        if (!now) continue;
        if (tol && r->w && tp >= r->a && tp < r->a + r->n) {   // (the PCM samples this range holds: the guards' denominator)
            uint64_t e1 = r->a + r->n < tp + tn ? r->a + r->n : tp + tn;
            t_n += (e1 - tp) / 2;
        }
        int stop = 0;   // (1: a mismatch is recorded; only PCM samples are still looked at, for t_max)
        for (uint64_t o = 0; o < r->n; o++) {
            if (now[o] == r->buf[o]) continue;
            uint64_t ad = r->a + o;
            if (tol && ad >= tp && ad - tp < tn) {   // (a PCM byte: compare the whole int16 sample it belongs to)
                uint64_t sa = tp + ((ad - tp) & ~1ull);
                if (sa >= r->a && sa + 2 <= r->a + r->n && sa + 2 <= tp + tn) {
                    uint64_t so = sa - r->a;
                    int rv = (int16_t)(r->buf[so] | r->buf[so + 1] << 8), lv = (int16_t)(now[so] | now[so + 1] << 8);
                    int d = rv > lv ? rv - lv : lv - rv;
                    if (d > t_max) t_max = d;
                    o = so + 1;
                    t_sum += (unsigned)d, t_over1 += d > 1;
                    if (d <= lim) { t_samp++; continue; }
                    t_over++;
                    if (stop) continue;
                    stop = 1;
                    snprintf(what, sizeof what, "PCM sample %#llx: row %d, lifted %d (|diff| %d over the %d LSB of %s)",
                             (unsigned long long)sa, rv, lv, d, lim, tol->why);
                    continue;
                }
            }
            if (stop) continue;
            stop = 1;
            int k = snprintf(what, sizeof what, "byte %#llx: row %02x, lifted %02x", (unsigned long long)(r->a + o), r->buf[o], now[o]);
            if (k > 0 && (size_t)k < sizeof what) sb_ctx(what + k, sizeof what - k, r->buf, now, r->a, r->n, o);
            if (!tol) break;
        }
        bad = stop;
        for (int m = 0; m < 2 && !bad; m++) {
            uint64_t ma = m ? r->a + r->n : r->a - SB_MARGIN;
            const uint8_t *p = r->hasm[m] ? real->g2h(real->ctx, ma, SB_MARGIN, 0) : NULL;
            for (int o = 0; p && o < SB_MARGIN; o++)
                if (p[o] != r->pre[m][o] && !sb_in_written(&sh, ma + o)) {
                    bad = 1; snprintf(what, sizeof what, "byte %#llx next to the row's writes: lifted wrote %02x", (unsigned long long)(ma + o), p[o]); break; }
        }
    }
    for (int i = 0; i < sh.nr; i++) free(sh.r[i].buf);
    free(sh.r);
    free(h);
    pthread_mutex_lock(&sb_lock);
    SbCount *n = &sb_count[k];
    if (!sh.bad && tol) {
        sb_tol_calls += !bad && t_samp, sb_tol_samples += t_samp, sb_tol_over += t_over;
        if (t_max > sb_tol_max) sb_tol_max = t_max;
        if (corrupt) sb_corrupt_calls++;
        else if (sb_tc.key) {   // (replayed stream: the guards and the per-stream result; real game calls feed neither)
            sb_g_n += t_n, sb_g_sum += t_sum, sb_g_over1 += t_over1;
            if (t_max > sb_tc.max) sb_tc.max = t_max;
            sb_tc.over += t_over;
        }
    }
    if (sh.bad) n->uncmp++;
    else {
        n->compared++;
        if (bad) {
            n->mism++;
            if (n->logged++ < 16)
                fprintf(stderr, "[sdkdiff] F mismatch %s%s: x0..x3 %#llx %#llx %#llx %#llx: %s\n", sb_name[k], synthetic ? " (synthetic)" : "",
                        (unsigned long long)a0, (unsigned long long)a1, (unsigned long long)a2, (unsigned long long)a3, what);
        }
        if (!(n->compared & (n->compared - 1)) && n->compared >= 64) sb_summary_line(k);
    }
    pthread_mutex_unlock(&sb_lock);
    return sh.bad ? 2 : bad;
}

// ---- synthetic inputs (hand-written per row; only rows listed here are fuzzed)
static uint64_t sb_rng(uint64_t *s) { *s ^= *s << 13; *s ^= *s >> 7; *s ^= *s << 17; return *s; }
static const uint8_t sb_u8set[] = {0x00, 0x41, 0x7F, 0x80, 0x8F, 0xBF, 0xC0, 0xC1, 0xC2, 0xDF, 0xE0, 0xE3, 0xED, 0xEF, 0xF0, 0xF4, 0xF5, 0xF7, 0xF8, 0xFC, 0xFF, 0x9F, 0xA0};
static const uint16_t sb_u16set[] = {0x0000, 0x0041, 0x007F, 0x0080, 0x07FF, 0x0800, 0x3042, 0xD7FF, 0xD800, 0xDBFF, 0xDC00, 0xDFFF, 0xE000, 0xFFFF};
static uint8_t sb_byte(uint64_t *r) { uint64_t v = sb_rng(r); return (v & 3) ? sb_u8set[(v >> 8) % sizeof sb_u8set] : (uint8_t)(v >> 16); }
static uint16_t sb_unit(uint64_t *r) { uint64_t v = sb_rng(r); return (v & 3) ? sb_u16set[(v >> 8) % (sizeof sb_u16set / 2)] : (uint16_t)(v >> 16); }

// ---- zlib rows (sys-host src/sdk/zlib.c): synthetic streams from a small deflate writer of our own (stored and
// fixed-Huffman blocks, greedy LZ77), in zlib / gzip / raw wrappers, then damaged (bit flips, cuts, short output,
// work buffers around the inflate-state bound, trailing bytes, the wrong wrapper)
typedef struct { uint8_t *p; size_t n, cap; uint32_t bits, nb; } SbBits;
static void sbz_put(SbBits *w, uint32_t v, uint32_t n) {
    w->bits |= v << w->nb, w->nb += n;
    while (w->nb >= 8) { if (w->n < w->cap) w->p[w->n] = (uint8_t)w->bits; w->n++; w->bits >>= 8, w->nb -= 8; }
}
static void sbz_flush(SbBits *w) { if (w->nb) sbz_put(w, 0, 8 - w->nb); }
static void sbz_huff(SbBits *w, uint32_t code, uint32_t len) {   // (Huffman codes go most significant bit first)
    uint32_t r = 0;
    for (uint32_t i = 0; i < len; i++) r |= ((code >> i) & 1) << (len - 1 - i);
    sbz_put(w, r, len);
}
static void sbz_lit(SbBits *w, uint32_t v) {
    if (v < 144) sbz_huff(w, 0x30 + v, 8); else if (v < 256) sbz_huff(w, 0x190 + v - 144, 9);
    else if (v < 280) sbz_huff(w, v - 256, 7); else sbz_huff(w, 0xC0 + v - 280, 8);
}
static const uint16_t sbz_lb[29] = {3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258};
static const uint8_t sbz_le[29] = {0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0};
static const uint16_t sbz_db[30] = {1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577};
static const uint8_t sbz_de[30] = {0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13};
static void sbz_fixed(SbBits *w, const uint8_t *d, size_t n, int last) {
    static int16_t head[4096];
    static int32_t prev[1 << 15];
    sbz_put(w, last, 1), sbz_put(w, 1, 2);
    for (int i = 0; i < 4096; i++) head[i] = -1;
    for (size_t i = 0; i < n;) {
        size_t best = 0, bd = 0;
        if (i + 3 <= n && n < (1u << 15)) {
            uint32_t h = (d[i] * 33u + d[i + 1] * 7u + d[i + 2]) & 4095;
            for (int32_t j = head[h], t = 0; j >= 0 && t < 16; j = prev[j], t++) {
                size_t l = 0;
                while (i + l < n && l < 258 && d[j + l] == d[i + l]) l++;
                if (l > best && i - (size_t)j <= 32768) best = l, bd = i - (size_t)j;
            }
            prev[i] = head[h], head[h] = (int16_t)(i < 32767 ? i : -1);
        }
        if (best >= 3) {
            int c = 28; while (sbz_lb[c] > best) c--;
            sbz_lit(w, 257 + c), sbz_put(w, (uint32_t)(best - sbz_lb[c]), sbz_le[c]);
            int e = 29; while (sbz_db[e] > bd) e--;
            sbz_huff(w, (uint32_t)e, 5), sbz_put(w, (uint32_t)(bd - sbz_db[e]), sbz_de[e]);
            i += best;
        } else sbz_lit(w, d[i++]);
    }
    sbz_lit(w, 256);
}
static void sbz_stored(SbBits *w, const uint8_t *d, size_t n, int last) {
    sbz_put(w, last, 1), sbz_put(w, 0, 2), sbz_flush(w);
    uint16_t len = (uint16_t)n, nlen = (uint16_t)~len;
    sbz_put(w, len & 0xFF, 8), sbz_put(w, len >> 8, 8), sbz_put(w, nlen & 0xFF, 8), sbz_put(w, nlen >> 8, 8);
    for (size_t i = 0; i < n; i++) sbz_put(w, d[i], 8);
}
static uint32_t sbz_crc(const uint8_t *d, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) { c ^= d[i]; for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1))); }
    return ~c;
}
static uint32_t sbz_adler(const uint8_t *d, size_t n) {
    uint32_t a = 1, b = 0;
    for (size_t i = 0; i < n; i++) a = (a + d[i]) % 65521, b = (b + a) % 65521;
    return b << 16 | a;
}
// a stream of plain[0..n) in wrapper wr (0 zlib, 1 gzip, 2 raw) at out; returns its size
static size_t sbz_stream(uint8_t *out, size_t cap, const uint8_t *plain, size_t n, int wr, uint64_t *r) {
    SbBits w = { out, 0, cap, 0, 0 };
    if (wr == 0) sbz_put(&w, 0x78, 8), sbz_put(&w, 0x9C, 8);
    if (wr == 1) { static const uint8_t g[10] = {0x1F, 0x8B, 8, 0, 0, 0, 0, 0, 0, 3}; for (int i = 0; i < 10; i++) sbz_put(&w, g[i], 8); }
    size_t cut = (sb_rng(r) & 1) ? n / 2 : n;   // (one or two blocks, each stored or fixed)
    for (int b = 0; b < 2; b++) {
        size_t a = b ? cut : 0, e = b ? n : cut;
        if (b && a == n) break;
        int last = b || cut == n;
        if (sb_rng(r) & 3) sbz_fixed(&w, plain + a, e - a, last); else sbz_stored(&w, plain + a, e - a, last);
    }
    sbz_flush(&w);
    uint32_t v = wr == 0 ? sbz_adler(plain, n) : sbz_crc(plain, n);
    if (wr == 0) for (int i = 3; i >= 0; i--) sbz_put(&w, (v >> (i * 8)) & 0xFF, 8);
    if (wr == 1) { for (int i = 0; i < 4; i++) sbz_put(&w, (v >> (i * 8)) & 0xFF, 8); for (int i = 0; i < 4; i++) sbz_put(&w, ((uint32_t)n >> (i * 8)) & 0xFF, 8); }
    return w.n < cap ? w.n : cap;
}
static const char *const sbz_words[] = {"the ", "zlib ", "row ", "stream ", "\n", "0000", "ABAB", "xyzzy ", "\xff\xfe", "level "};
// scratch layout (cap >= 0x30000): source at +0x1000 (< 0xF000), output at +0x10000, work at +0x20000 (0x10000)
static int sbz_gen(const char *name, uint8_t *m, size_t cap, Cpu *c, uint64_t *r) {
    uint64_t b = (uint64_t)(uintptr_t)m;
    int wr = strstr(name, "DecompressZlib") ? 0 : strstr(name, "DecompressGzip") ? 1 : strstr(name, "DecompressDeflate") ? 2 : -1;
    if (wr >= 0) {
        if (cap < 0x30000) return 0;
        size_t n = sb_rng(r) % 6000, i = 0;
        static uint8_t tmp[6000];
        while (i < n) {
            if (sb_rng(r) & 7) { const char *s = sbz_words[sb_rng(r) % 10]; while (*s && i < n) tmp[i++] = (uint8_t)*s++; }
            else tmp[i++] = (uint8_t)sb_rng(r);
        }
        unsigned mut = (unsigned)(sb_rng(r) % 16);
        int swr = mut == 14 ? (wr + 1 + (int)(sb_rng(r) & 1)) % 3 : wr;
        size_t sn = sbz_stream(m + 0x1000, 0xE000, tmp, n, swr, r);
        uint64_t dn = n + (sb_rng(r) % 64), wn = 0x10000;
        if (mut == 8 || mut == 9) { size_t at = sb_rng(r) % (sn ? sn : 1); m[0x1000 + at] ^= (uint8_t)(1u << (sb_rng(r) & 7)); }
        if (mut == 10) sn = sb_rng(r) % (sn + 1);
        if (mut == 11) dn = n ? sb_rng(r) % n : 0;
        if (mut == 12) wn = 0x1BE0 + sb_rng(r) % 0x40;
        if (mut == 13) { size_t k = sb_rng(r) % 64; for (size_t j = 0; j < k && sn < 0xE000; j++) m[0x1000 + sn++] = (uint8_t)sb_rng(r); }
        if (mut == 15) { if (sb_rng(r) & 1) sn = 0; else dn = 0; }
        c->x[0] = b + 0x10000, c->x[1] = dn, c->x[2] = b + 0x1000, c->x[3] = sn, c->x[4] = b + 0x20000, c->x[5] = wn;
        return 1;
    }
    if (strstr(name, "GetGzipDecompressedSize")) {
        for (int i = 0; i < 0x40; i++) m[0x100 + i] = (uint8_t)sb_rng(r);
        c->x[0] = b + 0x110, c->x[1] = sb_rng(r) % 0x30;
        return 1;
    }
    if (!strncmp(name, "nnutilZlib_crc32", 16) || !strncmp(name, "nnutilZlib_adler32", 18)) {
        size_t n = sb_rng(r) % 0x2000;
        for (size_t i = 0; i < n; i++) m[0x100 + i] = (uint8_t)sb_rng(r);
        uint64_t v = sb_rng(r);
        c->x[0] = (sb_rng(r) & 1) ? (v & 0xFFFFFFFFu) : v, c->x[1] = (sb_rng(r) % 16) ? b + 0x100 : 0, c->x[2] = n;
        size_t nl = strlen(name);
        if (!(nl > 2 && !strcmp(name + nl - 2, "_z")) && !(sb_rng(r) % 8)) c->x[2] |= 0xFFFFFFFF00000000ull;   // (uInt length: upper bits ignored)
        return 1;
    }
    return 0;
}

// ---- image.jpegdec (sys-host src/sdk/image_jpeg.c). The family is L2: its LIVE calls are never diffed (the
// JpegDecoder object is shared with the lifted Analyze, setters and getters); synthetic inputs use an object of their
// own in scratch that nothing else sees, so both sides run on it. Streams from sb_jpegw.h (our own writer, embedded
// in front of this file) up to 128 x 128, the call's choices from sbj_call (damage, denominator, format, alignment,
// size one off, a pool of 4 KiB to 128 KiB minus the strip; never an SDK abort case).
// Scratch layout (cap >= 0x60000): object at +0x40, stream at +0x1000 (< 0xF000), out at +0x10000 (0x30000), work at
// +0x40000 (0x20000).
#define SBJ_DECODE "_ZN2nn5image11JpegDecoder6DecodeEPvmiS2_m"
static int sbj_gen(const char *name, uint8_t *m, size_t cap, Cpu *c, uint64_t *r) {
    if (strcmp(name, SBJ_DECODE) || cap < 0x60000) return 0;
    uint64_t b = (uint64_t)(uintptr_t)m;
    uint32_t W, H;
    size_t n = sbj_write(m + 0x1000, 0xE000, sb_rng(r), 128, 128, &W, &H);
    SbjCall k;
    sbj_call(sb_rng(r), m + 0x1000, &n, W, H, 0x20000, &k);
    sbj_obj(m + 0x40, k.data ? b + 0x1000 : 0, n, k.denom, k.fmt, k.w, k.h);
    c->x[0] = b + 0x40, c->x[1] = b + 0x10000 + k.mis, c->x[2] = k.olen, c->x[3] = (uint32_t)k.align;
    c->x[4] = b + 0x40000, c->x[5] = k.strip + k.pool;
    return 1;
}

// Fills scratch and the argument registers for row name; 0 = no generator for this row.
static int sb_gen(const char *name, uint8_t *m, size_t cap, Cpu *c, uint64_t *r) {
    uint64_t b = (uint64_t)(uintptr_t)m;
    memset(m, 0xA5, cap);
    if (sbz_gen(name, m, cap, c, r)) return 1;
    if (sbj_gen(name, m, cap, c, r)) return 1;
    if (!strcmp(name, "_ZN2nn4util27ConvertCharacterUtf8ToUtf32EPjPKc") || !strcmp(name, "_ZN2nn4util30PickOutCharacterFromUtf8StringEPcPPKc")) {
        for (int i = 0; i < 6; i++) m[0x100 + i] = sb_byte(r);
        if (!strcmp(name, "_ZN2nn4util27ConvertCharacterUtf8ToUtf32EPjPKc")) { c->x[0] = b + 0x40; c->x[1] = b + 0x100 + (sb_rng(r) & 1); return 1; }
        uint64_t p = b + 0x100;
        memcpy(m + 0x80, &p, 8);
        c->x[0] = b + 0x40, c->x[1] = b + 0x80;
        return 1;
    }
    if (!strcmp(name, "_ZN2nn4util30ConvertStringUtf8ToUtf16NativeEPtiPKci")) {
        int n = (int)(sb_rng(r) % 13), cap16 = (int)(sb_rng(r) % 17);
        for (int i = 0; i < n; i++) m[0x200 + i] = sb_byte(r);
        c->x[0] = b + 0x40, c->x[1] = (uint32_t)cap16, c->x[2] = b + 0x200, c->x[3] = (uint32_t)(n ? sb_rng(r) % (n + 1) : 0);
        return 1;
    }
    if (!strcmp(name, "_ZN2nn4util30ConvertStringUtf16NativeToUtf8EPciPKti")) {
        int n = (int)(sb_rng(r) % 9), cap8 = (int)(sb_rng(r) % 25);
        for (int i = 0; i < n; i++) { uint16_t u = sb_unit(r); memcpy(m + 0x200 + 2 * i, &u, 2); }
        c->x[0] = b + 0x40, c->x[1] = (uint32_t)cap8, c->x[2] = b + 0x200, c->x[3] = (uint32_t)(n ? sb_rng(r) % (n + 1) : 0);
        return 1;
    }
    if (!strncmp(name, "_ZN2nn4util16BinaryFileHeader", 30)) {
        for (int i = 0; i < 0x20; i++) m[0x100 + i] = (uint8_t)sb_rng(r);
        if (sb_rng(r) & 1) m[0x116] = m[0x117] = 0;
        if (sb_rng(r) & 1) memset(m + 0x118, 0, 4);
        c->x[0] = b + 0x100, c->x[1] = sb_rng(r) & 3;
        return 1;
    }
    if (!strncmp(name, "_ZN2nn4util15RelocationTable", 28)) {
        // a file at m+0x100 (0x800 bytes): header, data words at +0x40..+0x400, the table at +0x500
        uint8_t *f = m + 0x100, *t = f + 0x500;
        memset(f, 0, 0x800);
        f[0x14] = (uint8_t)sb_rng(r);
        for (int i = 0x40; i < 0x400; i += 8) { uint64_t v = (sb_rng(r) & 3) ? sb_rng(r) >> 20 : 0; memcpy(f + i, &v, 8); }
        int32_t nsec = (int32_t)(sb_rng(r) % 3), ent = 0;
        uint32_t pos = 0x500;
        memcpy(t + 4, &pos, 4), memcpy(t + 8, &nsec, 4);
        uint8_t *e0 = t + 0x10 + nsec * 0x18;
        for (int s = 0; s < nsec; s++) {
            uint8_t *sec = t + 0x10 + s * 0x18;
            uint64_t ptr = (sb_rng(r) & 1) ? 0 : 0x10000000ull + (sb_rng(r) & 0xFFFF0);
            uint32_t sp = (uint32_t)(sb_rng(r) & 0xFF0);
            int32_t cnt = (int32_t)(sb_rng(r) % 4);
            memcpy(sec, &ptr, 8), memcpy(sec + 8, &sp, 4), memcpy(sec + 0x10, &ent, 4), memcpy(sec + 0x14, &cnt, 4);
            for (int j = 0; j < cnt; j++, ent++) {
                uint8_t *en = e0 + ent * 8;
                uint32_t ep = 0x40 + (uint32_t)(sb_rng(r) % 0x60) * 8;
                uint16_t ns = (uint16_t)(sb_rng(r) % 4);
                uint8_t no = (uint8_t)(sb_rng(r) % 4), np = (uint8_t)(sb_rng(r) % 3);   // (at most 3 x 5 words past ep: inside the data)
                memcpy(en, &ep, 4), memcpy(en + 4, &ns, 2), en[6] = no, en[7] = np;
            }
        }
        c->x[0] = b + 0x100 + 0x500;
        return 1;
    }
    return 0;
}

static void sb_fuzz(uint32_t k, char res, const Cpu *c, SbHost host, SbTwin twin, unsigned n) {
    const SbEnv *real = nxglue_sdk_slots[k].env;
    size_t cap = 0x60000;   // (the zlib rows' layout needs 0x30000, image.jpegdec's 0x60000)
    uint8_t *m = aligned_alloc(64, cap);
    Cpu *t = aligned_alloc(16, sizeof(Cpu));
    if (!m || !t) { free(m); free(t); return; }
    if (real->g2h(real->ctx, (uint64_t)(uintptr_t)m, cap, 0) != m) {
        fprintf(stderr, "[sdkdiff] F %s: no synthetic inputs (guest addresses are not host addresses here)\n", sb_name[k]);
        free(m); free(t); return;
    }
    uint64_t seed = 0x9E3779B97F4A7C15ull ^ k, bad = 0, unc = 0, ran = 0;
    for (unsigned i = 0; i < n; i++) {
        memcpy(t, c, sizeof(Cpu));
        if (!sb_gen(sb_name[k], m, cap, t, &seed)) break;
        int v = sb_both(k, res, t, host, twin, 1);
        bad += v == 1, unc += v == 2;
        ran++;
    }
    fprintf(stderr, "[sdkdiff] F synthetic %s: %llu input(s), %llu mismatch(es), %llu not comparable%s\n", sb_name[k], (unsigned long long)ran,
            (unsigned long long)bad, (unsigned long long)unc, ran ? "" : " (no generator for this row)");
    free(m); free(t);
}

// ---- mode F for the codec.opus rows without a game caller: <PREFIX>_SDKDIFF_OPUS=<file> runs recorded
// Opus streams through Initialize / GetSampleRate / GetChannelCount / DecodeOpusInterleaved / Reset / Finalize on both
// sides (sb_both: the row on a shadow, the lifted twin on real memory), in scratch memory, at the first mode-F call of
// any row (the codec rows need not be in NXGLUE_DEBUG_TEST=sdkdiff; they must be bound). Every packet goes through both sides
// in order, so the row's host decoder and the twin's state in the work buffer see the same inputs. Extra synthetic
// calls between packets (<PREFIX>_SDKDIFF_OPUS_FUZZ=<1 in N>, default 8; 0 = none): a bit-flipped or truncated copy of
// the packet, a header size past the buffer, a buffer under 8 bytes, an output buffer too small, a reset; and once per
// stream Initialize with a bad rate / channel count on a second struct. <PREFIX>_SDKDIFF_OPUS_MAX=<n>: packets per
// stream (default all). <PREFIX>_SDKDIFF_OPUS_BENCH=<reps>: afterwards each side alone decodes every stream reps times
// (own structs), the cost per packet of the row vs the lifted twin. The file (local, made from the user's own game
// files; never commit): per stream u32 rate, u32 channels, u32 packets (little-endian), then the packets as the SDK
// takes them (u32 BE payload size, u32 BE final range, payload).
#include <time.h>
#define SB_OP_INIT "_ZN2nn5codec21InitializeOpusDecoderEPNS0_15OpusDecoderTypeEiiPvm"
#define SB_OP_FINI "_ZN2nn5codec19FinalizeOpusDecoderEPNS0_15OpusDecoderTypeE"
#define SB_OP_RESET "_ZN2nn5codec16ResetOpusDecoderEPNS0_15OpusDecoderTypeE"
#define SB_OP_RATE "_ZN2nn5codec24GetOpusDecoderSampleRateEPKNS0_15OpusDecoderTypeE"
#define SB_OP_CH "_ZN2nn5codec26GetOpusDecoderChannelCountEPKNS0_15OpusDecoderTypeE"
#define SB_OP_DEC "_ZN2nn5codec21DecodeOpusInterleavedEPNS0_15OpusDecoderTypeEPmPiPsmPKvm"
#define SB_OP_WORK 0x10000u
typedef struct { const SbRowRef *init, *fini, *reset, *rate, *ch, *dec; unsigned long calls, mism, uncmp, pcm, fuzz, kind_n[8], kind_bad[8], real_bad; } SbOp;
typedef struct { uint8_t *t, *t2, *w, *w2, *pcm, *pk, *out; } SbOpMem;
static uint32_t sb_be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static void sb_put_be32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24), p[1] = (uint8_t)(v >> 16), p[2] = (uint8_t)(v >> 8), p[3] = (uint8_t)v; }
static uint64_t sb_A(const void *p) { return (uint64_t)(uintptr_t)p; }
// one call on both sides; returns the twin's x0 (the game-visible result)
static uint64_t sb_op_call(SbOp *o, const SbRowRef *r, const Cpu *base, Cpu *t, uint64_t a0, uint64_t a1, uint64_t a2,
                           uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6) {
    memcpy(t, base, sizeof(Cpu));
    t->x[0] = a0, t->x[1] = a1, t->x[2] = a2, t->x[3] = a3, t->x[4] = a4, t->x[5] = a5, t->x[6] = a6;
    int v = sb_both(r->slot, r->res, t, r->host, r->twin, 1);
    o->calls++, o->mism += v == 1, o->uncmp += v == 2;
    return t->x[0];
}
static long sb_env_num(const char *suffix, long def) {
    char n[128];
    snprintf(n, sizeof n, "%s_SDKDIFF_OPUS%s", SB_PREFIX, suffix);
    const char *v = getenv(n);
    return v && *v ? strtol(v, NULL, 10) : def;
}
static double sb_now(void) { struct timespec ts; timespec_get(&ts, TIME_UTC);   /* (C11: the thunks build without POSIX) */ return ts.tv_sec + ts.tv_nsec * 1e-9; }

// one stream: d = its packets (count n), on both sides; fz = fuzz 1-in-N (0 = none)
static void sb_op_stream(SbOp *o, const SbOpMem *m, const Cpu *c, Cpu *t, int32_t rate, int32_t ch, const uint8_t *d,
                         size_t dn, uint32_t n, long fz, uint64_t *rng, const char *key, const char *fails) {
    uint64_t T = sb_A(m->t), W = sb_A(m->w), P = sb_A(m->pcm), K = sb_A(m->pk), OC = sb_A(m->out), OS = sb_A(m->out + 0x40);
    uint64_t psz = 5760u * (uint64_t)ch * 2u;
    const char *oref;
    sb_tc.key = key, sb_tc.lsb = sb_lsb_for(key, &oref), sb_tc.corrupt = 0, sb_tc.max = 0, sb_tc.over = 0;
    memset(m->t, 0, 0x40);
    if ((uint32_t)sb_op_call(o, o->init, c, t, T, (uint32_t)rate, (uint32_t)ch, W, SB_OP_WORK, 0, 0)) {
        fprintf(stderr, "[sdkdiff] F opus: Initialize(%d Hz, %d ch) refused by the lifted SDK: stream skipped\n", rate, ch);
        sb_tc.key = NULL;
        return;
    }
    sb_op_call(o, o->rate, c, t, T, 0, 0, 0, 0, 0, 0);
    sb_op_call(o, o->ch, c, t, T, 0, 0, 0, 0, 0, 0);
    if (fz) {   // bad Initialize arguments on a second struct (both sides refuse: nothing to keep)
        static const int32_t bad[][2] = {{44100, 2}, {48000, 0}, {48000, 3}, {0, 1}, {-48000, 1}};
        const int32_t *b = bad[sb_rng(rng) % 5];
        memset(m->t2, 0x5a, 0x40);
        uint64_t r = sb_op_call(o, o->init, c, t, sb_A(m->t2), (uint32_t)b[0], (uint32_t)b[1], sb_A(m->w2), SB_OP_WORK, 0, 0);
        o->fuzz++;
        if (!(uint32_t)r) sb_op_call(o, o->fini, c, t, sb_A(m->t2), 0, 0, 0, 0, 0, 0);
    }
    size_t off = 0;
    for (uint32_t i = 0; i < n && off + 8 <= dn; i++) {
        uint32_t len = sb_be32(d + off);
        if (off + 8 + len > dn || len > 0xF00) break;
        const uint8_t *pk = d + off;
        off += 8 + len;
        if (fz && sb_rng(rng) % (uint64_t)fz == 0) {   // a synthetic call first (both sides see it: states stay equal)
            uint64_t v = sb_rng(rng);
            uint64_t ps = psz, ks = len + 8;
            memcpy(m->pk, pk, len + 8);
            switch (v % 7) {
            case 0: if (len) m->pk[8 + (v >> 8) % len] ^= (uint8_t)(1u << ((v >> 20) & 7)); break;       // a flipped bit
            case 1: if (len > 1) { uint32_t l2 = 1 + (uint32_t)((v >> 8) % (len - 1)); sb_put_be32(m->pk, l2); ks = l2 + 8; } break;  // truncated
            case 2: sb_put_be32(m->pk, len + 1 + (uint32_t)((v >> 8) & 0xFF)); break;                     // size past the buffer
            case 3: ks = (v >> 8) % 8; break;                                                               // under 8 bytes
            case 4: ps = (v >> 8) % psz; break;                                                             // output too small (or 0)
            case 5: sb_op_call(o, o->reset, c, t, T, 0, 0, 0, 0, 0, 0); ks = ~0ull; break;               // a reset, then the packet below
            case 6: for (uint32_t j = 0; j < len; j++) m->pk[8 + j] = (uint8_t)sb_rng(rng); break;         // noise payload, real TOC kept
            }
            if (v % 7 == 6 && len) m->pk[8] = pk[8];
            memset(m->out, 0xEE, 0x80);
            unsigned long b0 = o->mism;
            // corrupt input (rule 4): all kinds but the reset; afterwards both sides are reset so that the (legitimately
            // different) concealment state of two decoder versions does not leak into the clean packets that follow
            int cor = v % 7 != 5;
            sb_tc.corrupt = cor;
            if (ks != ~0ull) sb_op_call(o, o->dec, c, t, T, OC, OS, P, ps, K, ks);
            sb_tc.corrupt = 0;
            if (cor) sb_op_call(o, o->reset, c, t, T, 0, 0, 0, 0, 0, 0);
            o->fuzz++, o->kind_n[v % 7]++, o->kind_bad[v % 7] += o->mism - b0;
        }
        memcpy(m->pk, pk, len + 8);
        memset(m->out, 0xEE, 0x80);
        unsigned long b1 = o->mism;
        uint64_t rr = sb_op_call(o, o->dec, c, t, T, OC, OS, P, psz, K, len + 8);
        o->real_bad += o->mism - b1;
        if (!(uint32_t)rr) {
            int32_t got;
            memcpy(&got, m->out + 0x40, 4);
            if (got > 0) o->pcm += (unsigned long)got * (unsigned long)ch;
        }
    }
    sb_op_call(o, o->fini, c, t, T, 0, 0, 0, 0, 0, 0);
    if (sb_tc.over) {   // rule 5: over the limit with no valid override
        fprintf(stderr, "[sdkdiff] F opus STREAM OVER %s: max |diff| %d, %lu sample(s) over the %d LSB limit%s%s\n", key, sb_tc.max, sb_tc.over,
                sb_tc.lsb, oref ? " of override " : " (no override)", oref ? oref : "");
        sb_streams_over++;
        FILE *ff = fails && *fails ? fopen(fails, "a") : NULL;
        if (ff) { fprintf(ff, "%s\t%d\t%lu\t%d\t%s\n", key, sb_tc.max, sb_tc.over, sb_tc.lsb, sb_dec_version()); fclose(ff); }
    }
    sb_tc.key = NULL;
}

// cost of one side alone: row (host with the real env) or twin, every packet of the stream, own struct + work buffer
static double sb_op_bench(const SbOp *o, const SbOpMem *m, const Cpu *c, Cpu *t, int twin, int32_t rate, int32_t ch,
                          const uint8_t *d, size_t dn, uint32_t n, unsigned long *pk_out) {
    const SbRowRef *rs[3] = {o->init, o->dec, o->fini};
    const void *env[3];
    for (int i = 0; i < 3; i++) env[i] = nxglue_sdk_slots[rs[i]->slot].env;
    uint64_t T = sb_A(m->t2), W = sb_A(m->w2), P = sb_A(m->pcm), K = sb_A(m->pk), OC = sb_A(m->out), OS = sb_A(m->out + 0x40);
#define SB_ONE(i) (twin ? rs[i]->twin(t) : rs[i]->host(t, env[i]))
    memset(m->t2, 0, 0x40);
    memcpy(t, c, sizeof(Cpu)); t->x[0] = T, t->x[1] = (uint32_t)rate, t->x[2] = (uint32_t)ch, t->x[3] = W, t->x[4] = SB_OP_WORK;
    SB_ONE(0);
    if ((uint32_t)t->x[0]) return 0;
    double t0 = sb_now();
    size_t off = 0;
    unsigned long k = 0;
    for (uint32_t i = 0; i < n && off + 8 <= dn; i++) {
        uint32_t len = sb_be32(d + off);
        if (off + 8 + len > dn || len > 0xF00) break;
        memcpy(m->pk, d + off, len + 8);
        off += 8 + len;
        memcpy(t, c, sizeof(Cpu));
        t->x[0] = T, t->x[1] = OC, t->x[2] = OS, t->x[3] = P, t->x[4] = 5760u * (uint64_t)ch * 2u, t->x[5] = K, t->x[6] = len + 8;
        SB_ONE(1);
        k++;
    }
    double dt = sb_now() - t0;
    memcpy(t, c, sizeof(Cpu)); t->x[0] = T;
    SB_ONE(2);
#undef SB_ONE
    *pk_out += k;
    return dt;
}

static void sb_opus(const Cpu *c, const char *path) {
    SbOp o;
    char *names = NULL, *nmp;   // (stream names, one per line, in file order; local)
    memset(&o, 0, sizeof o);
    o.init = sb_row_find(SB_OP_INIT), o.fini = sb_row_find(SB_OP_FINI), o.reset = sb_row_find(SB_OP_RESET);
    o.rate = sb_row_find(SB_OP_RATE), o.ch = sb_row_find(SB_OP_CH), o.dec = sb_row_find(SB_OP_DEC);
    const SbRowRef *all[6] = {o.init, o.fini, o.reset, o.rate, o.ch, o.dec};
    for (int i = 0; i < 6; i++)
        if (!all[i] || !nxglue_sdk_slots[all[i]->slot].fn) { fprintf(stderr, "[sdkdiff] F opus: the codec.opus rows are not all bound in this build: nothing run\n"); return; }
    pthread_mutex_lock(&sb_lock);
    for (int i = 0; i < 6; i++) if (!sb_name[all[i]->slot]) sb_name[all[i]->slot] = all[i]->name;
    pthread_mutex_unlock(&sb_lock);
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "[sdkdiff] F opus: cannot open %s\n", path); return; }
    fseek(f, 0, SEEK_END);
    long fl = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *fd = fl > 0 ? malloc((size_t)fl) : NULL;
    if (!fd || fread(fd, 1, (size_t)fl, f) != (size_t)fl) { fclose(f); free(fd); fprintf(stderr, "[sdkdiff] F opus: cannot read %s\n", path); return; }
    fclose(f);
    SbOpMem m;   // one block, 0x100-byte gaps between the buffers: the margin check never sees another buffer or a heap header
    const size_t sz[7] = {0x100, 0x100, SB_OP_WORK, SB_OP_WORK, 0x8000, 0x2000, 0x100};
    uint8_t **dst[7] = {&m.t, &m.t2, &m.w, &m.w2, &m.pcm, &m.pk, &m.out}, *blk = aligned_alloc(64, 0x100 + 2 * SB_OP_WORK + 0xA300 + 8 * 0x100);
    for (int i = 0, o = 0x100; i < 7; o += (int)sz[i] + 0x100, i++) *dst[i] = blk ? blk + o : NULL;
    Cpu *t = aligned_alloc(16, sizeof(Cpu));
    const SbEnv *real = nxglue_sdk_slots[o.init->slot].env;
    if (!m.t || !m.t2 || !m.w || !m.w2 || !m.pcm || !m.pk || !m.out || !t || real->g2h(real->ctx, sb_A(m.w), SB_OP_WORK, 0) != m.w) {
        fprintf(stderr, "[sdkdiff] F opus: no scratch memory the guest sees at the same address: nothing run\n");
        goto out;
    }
    memset(m.w, 0, SB_OP_WORK), memset(m.w2, 0, SB_OP_WORK), memset(m.pk, 0, 0x2000);
    long max = sb_env_num("_MAX", 0), fz = sb_env_num("_FUZZ", 8), reps = sb_env_num("_BENCH", 0);
    uint64_t rng = 0x243F6A8885A308D3ull;
    unsigned long streams = 0, packets = 0;
    double t0 = sb_now();
    char nmenv[160];
    snprintf(nmenv, sizeof nmenv, "%s_SDKDIFF_OPUS_NAMES", SB_PREFIX);
    nmp = NULL;
    const char *np = getenv(nmenv), *ovp, *fails;
    if (np && *np) {
        FILE *nf = fopen(np, "rb");
        long nl = 0;
        if (nf && !fseek(nf, 0, SEEK_END) && (nl = ftell(nf)) > 0 && !fseek(nf, 0, SEEK_SET) && (names = calloc(1, (size_t)nl + 1)) && fread(names, 1, (size_t)nl, nf) != (size_t)nl) free(names), names = NULL;
        if (nf) fclose(nf);
        if (!names) fprintf(stderr, "[sdkdiff] F opus: cannot read the names file %s: streams are keyed #<index>\n", np);
    }
    nmp = names;
    snprintf(nmenv, sizeof nmenv, "%s_SDKDIFF_OPUS_OVERRIDES", SB_PREFIX);
    ovp = getenv(nmenv);
    if (ovp && *ovp && sb_ov_load(ovp)) fprintf(stderr, "[sdkdiff] F opus: cannot read the overrides file %s: no overrides\n", ovp);
    snprintf(nmenv, sizeof nmenv, "%s_SDKDIFF_OPUS_FAILS", SB_PREFIX);
    fails = getenv(nmenv);
    unsigned long idx = 0;
    for (int pass = 0; pass < 1 + (reps > 0 ? 2 : 0); pass++) {
        double tm[2] = {0, 0};
        unsigned long pk[2] = {0, 0};
        size_t p = 0;
        while (p + 12 <= (size_t)fl) {
            uint32_t h[3];
            memcpy(h, fd + p, 12);
            p += 12;
            size_t s0 = p;
            uint32_t n = 0;
            while (n < h[2] && p + 8 <= (size_t)fl && p + 8 + sb_be32(fd + p) <= (size_t)fl) p += 8 + sb_be32(fd + p), n++;
            uint32_t use = max > 0 && (uint32_t)max < n ? (uint32_t)max : n;
            char key[160];
            if (pass == 0) {
                snprintf(key, sizeof key, "#%lu", idx);
                if (nmp && *nmp) { size_t l = strcspn(nmp, "\r\n"); snprintf(key, sizeof key, "%.*s", (int)l, nmp); nmp += l; while (*nmp == '\r' || *nmp == '\n') nmp++; }
                sb_op_stream(&o, &m, c, t, (int32_t)h[0], (int32_t)h[1], fd + s0, p - s0, use, fz, &rng, key, fails);
                streams++, packets += use, idx++;
            }
            else for (long r = 0; r < reps; r++) {   // pass 1: the row alone, pass 2: the twin alone
                tm[pass - 1] += sb_op_bench(&o, &m, c, t, pass == 2, (int32_t)h[0], (int32_t)h[1], fd + s0, p - s0, use, &pk[pass - 1]);
            }
        }
        if (pass == 0)
            fprintf(stderr, "[sdkdiff] F opus: %lu stream(s), %lu packet(s), %lu call(s) compared both sides (%lu synthetic), "
                    "%lu mismatch(es), %lu not comparable, %lu PCM sample(s) compared, %.1f s\n", streams, packets, o.calls, o.fuzz,
                    o.mism + (sb_guard_eval() ? 1 : 0), o.uncmp, o.pcm, sb_now() - t0);
        if (pass == 0) {
            fprintf(stderr, "[sdkdiff] F opus: recorded packets: %lu mismatch(es); synthetic decode kinds (flip, truncate, size past, under 8, small out, reset, noise) calls/mismatches:", o.real_bad);
            for (int q = 0; q < 7; q++) fprintf(stderr, " %lu/%lu", o.kind_n[q], o.kind_bad[q]);
            fprintf(stderr, "\n");
            pthread_mutex_lock(&sb_lock);
            sb_tol_line();
            pthread_mutex_unlock(&sb_lock);
        }
        else
            fprintf(stderr, "[sdkdiff] F opus bench %s alone: %lu packet(s) in %.3f s = %.2f us/packet\n", pass == 1 ? "row" : "lifted twin",
                    pk[pass - 1], tm[pass - 1], pk[pass - 1] ? tm[pass - 1] * 1e6 / (double)pk[pass - 1] : 0.0);
    }
out:
    free(names), free(blk), free(t), free(fd);
}
// ---- mode F for image.jpegdec on recorded streams: <PREFIX>_SDKDIFF_JPEG=<file> (local, made from the user's own
// game files; never commit): records of a u32 length (little-endian) and the stream. At the first mode-F call of any
// row (the row must be bound; it need not be in NXGLUE_DEBUG_TEST=sdkdiff), each record runs through Decode on both sides
// (sb_both, an object of our own in scratch: the family is L2, see sbj_gen) four times: d0 RGBA align 1, d0 RGB
// align 4, 2*d0 RGBA align 64 (d0 = 8 stays 8), and d0 RGBA with a 64 KiB work buffer (libjpeg's pool runs out on
// large images: both sides must say -64 at the same point), where d0 is the smallest of 1/2/4/8 whose RGBA output
// fits one shadow range (1 MiB). A record with no SOFn size, or too large at 1/8, is counted "skipped".
// <PREFIX>_SDKDIFF_JPEG_MAX=<n>: records (default all).
#define SBJ_WORK (16u << 20)
static void sb_jpeg(const Cpu *c, const char *path) {
    const SbRowRef *row = sb_row_find(SBJ_DECODE);
    if (!row) { fprintf(stderr, "[sdkdiff] F jpeg: %s is not bound in this build: nothing run\n", SBJ_DECODE); return; }
    FILE *f = fopen(path, "rb");
    long fl = -1;
    uint8_t *fd = NULL;
    if (!f || fseek(f, 0, SEEK_END) || (fl = ftell(f)) <= 0 || fseek(f, 0, SEEK_SET) || !(fd = malloc((size_t)fl)) || fread(fd, 1, (size_t)fl, f) != (size_t)fl) {
        if (f) fclose(f);
        free(fd);
        fprintf(stderr, "[sdkdiff] F jpeg: cannot read %s\n", path);
        return;
    }
    fclose(f);
    char nm[160];
    snprintf(nm, sizeof nm, "%s_SDKDIFF_JPEG_MAX", SB_PREFIX);
    const char *mx = getenv(nm);
    long max = mx && *mx ? strtol(mx, NULL, 10) : 0;
    uint32_t big = 0;
    for (size_t p = 0; p + 4 <= (size_t)fl;) { uint32_t l; memcpy(&l, fd + p, 4); p += 4; if (l > (size_t)fl - p) break; if (l > big) big = l; p += l; }
    // one block: object, stream, out (1 MiB), work; 0x100-byte gaps (the margin check never sees another buffer)
    size_t o_obj = 0x100, o_dat = 0x200, o_out = (o_dat + big + 0x1FFu) & ~(size_t)0xFF, o_wrk = o_out + (1u << 20) + 0x100;
    uint8_t *blk = aligned_alloc(64, o_wrk + SBJ_WORK + 0x10000);
    Cpu *t = aligned_alloc(16, sizeof(Cpu));
    const SbEnv *real = nxglue_sdk_slots[row->slot].env;
    unsigned long recs = 0, calls = 0, mism = 0, uncmp = 0, skipped = 0, st_ok = 0;
    double t0 = sb_now();
    if (!blk || !t || real->g2h(real->ctx, sb_A(blk), o_wrk + SBJ_WORK, 0) != blk) {
        fprintf(stderr, "[sdkdiff] F jpeg: no scratch memory the guest sees at the same address: nothing run\n");
        goto out;
    }
    pthread_mutex_lock(&sb_lock);
    if (!sb_name[row->slot]) sb_name[row->slot] = row->name;
    pthread_mutex_unlock(&sb_lock);
    for (size_t p = 0; p + 4 <= (size_t)fl && (max <= 0 || (long)recs < max);) {
        uint32_t l, W = 0, H = 0;
        memcpy(&l, fd + p, 4);
        p += 4;
        if (l > (size_t)fl - p) break;
        const uint8_t *s = fd + p;
        p += l;
        recs++;
        int32_t d0 = 1;
        if (!sbj_dims(s, l, &W, &H) || !W || !H) { skipped++; continue; }
        while (d0 < 8 && (uint64_t)((W + (uint32_t)d0 - 1) / (uint32_t)d0) * ((H + (uint32_t)d0 - 1) / (uint32_t)d0) * 4u > (1u << 20) - 0x100) d0 *= 2;
        if ((uint64_t)((W + 7) / 8) * ((H + 7) / 8) * 4u > (1u << 20) - 0x100) { skipped++; continue; }
        static const int32_t fmt_v[4] = {0, 1, 0, 0}, al_v[4] = {1, 4, 64, 1};
        for (int v = 0; v < 4; v++) {
            int32_t dn = v == 2 && d0 < 8 ? d0 * 2 : d0, fmt = fmt_v[v];
            int32_t w = (int32_t)((W + (uint32_t)dn - 1) / (uint32_t)dn), h = (int32_t)((H + (uint32_t)dn - 1) / (uint32_t)dn);
            memcpy(blk + o_dat, s, l);
            memset(blk + o_out, 0xA5, 1u << 20);
            sbj_obj(blk + o_obj, sb_A(blk + o_dat), l, dn, fmt, w, h);
            uint64_t strip = sbj_strip(fmt, w), wsz = strip + (v == 3 ? 0x10000u : SBJ_WORK - strip);
            if (strip >= SBJ_WORK || sbj_span(w, h, al_v[v], fmt) > (1u << 20) - 0x100) continue;
            memcpy(t, c, sizeof(Cpu));
            t->x[0] = sb_A(blk + o_obj), t->x[1] = sb_A(blk + o_out), t->x[2] = 1u << 20, t->x[3] = (uint32_t)al_v[v];
            t->x[4] = sb_A(blk + o_wrk), t->x[5] = wsz;
            int r = sb_both(row->slot, row->res, t, row->host, row->twin, 1);
            calls++, mism += r == 1, uncmp += r == 2, st_ok += r != 2 && (uint32_t)t->x[0] == 0;
        }
    }
    fprintf(stderr, "[sdkdiff] F jpeg: %lu record(s) (%lu skipped), %lu call(s) compared both sides (%lu status 0), %lu mismatch(es), "
            "%lu not comparable, %.1f s\n", recs, skipped, calls, st_ok, mism, uncmp, sb_now() - t0);
out:
    free(blk), free(t), free(fd);
}

// One row's synthetic inputs, once per run, if its slot has the knob with fuzz > 0.
static void sb_fuzz_try(uint32_t k, const char *name, char res, const Cpu *c, SbHost host, SbTwin twin) {
    int32_t sk = nxglue_sdk_slots[k].skip;
    unsigned fuzz = ((uint32_t)sk >> 16) & 0x3FFF;
    if (!(sk & NXRT_SDK_DIFF) || !fuzz) return;
    pthread_mutex_lock(&sb_lock);
    int go = !sb_count[k].fuzzed;
    sb_count[k].fuzzed = 1;
    if (!sb_name[k]) sb_name[k] = name;
    pthread_mutex_unlock(&sb_lock);
    if (go) sb_fuzz(k, res, c, host, twin, fuzz);
}
// (generated by sdkbind after the thunks: sb_fuzz_try for every slot)
static void sb_fuzz_all(const Cpu *c);
static int sb_all_done;

static void sb_diff(uint32_t k, const char *name, char res, Cpu *c, SbHost host, SbTwin twin) {
    int32_t sk = nxglue_sdk_slots[k].skip;
    uint32_t every = (uint32_t)sk & 0xFFFF, fuzz = ((uint32_t)sk >> 16) & 0x3FFF;
    int first = 0;
    unsigned long call;
    pthread_mutex_lock(&sb_lock);
    static int opus_done;
    int opus = !opus_done;
    opus_done = 1;
    if (!sb_atexit_done) { sb_atexit_done = 1; atexit(sb_atexit); }
    if (!sb_name[k]) sb_name[k] = name;
    call = sb_count[k].calls++;
    if (fuzz && !sb_all_done) sb_all_done = 1, first = 1;
    pthread_mutex_unlock(&sb_lock);
    if (opus) {   // (the codec.opus streams and the recorded JPEG streams: once, at the first mode-F call of any row)
        const char *p = getenv(SB_PREFIX "_SDKDIFF_OPUS");
        if (p && *p) sb_opus(c, p);
        p = getenv(SB_PREFIX "_SDKDIFF_JPEG");
        if (p && *p) sb_jpeg(c, p);
    }
    if (fuzz) sb_fuzz_try(k, name, res, c, host, twin);
    if (first) sb_fuzz_all(c);
    if (every > 1 && call % every) { twin(c); return; }
    sb_both(k, res, c, host, twin, 0);
}
