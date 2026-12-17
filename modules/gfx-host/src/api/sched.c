// gfx-host: the one worker scheduler. Three classes with strict priority and aging; within a class,
// deficit round-robin across plugins (bucket 0 is the library's own jobs), each job weighted by its estimated cost,
// FIFO within a bucket; coalescing on (kind, key); stale jobs dropped before they run; with n >= 2 workers one is
// reserved for CRITICAL and I/O jobs run on at most n - 1. Under GFXHOST_CFG_SYNC_WORKERS gfxhost_run_jobs drives
// it on the calling thread as one worker (no reservation, no cap). Times come from the platform clock (CONTRACTS §3).
// SPDX-License-Identifier: MIT
#include <time.h>

#include "api.h"

uint64_t gfxhost__now_ns(GfxhostInstance *inst) {
    if (inst && inst->has_platform && inst->platform.now_ns) return inst->platform.now_ns(inst->platform.ctx);
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

#define CI(c) ((c) - GFXHOST_JOB_CRITICAL)   // class -> index 0..2

int gfxhost__sched_init(GfxhostSched *s, uint32_t buckets) {
    memset(s, 0, sizeof *s);
    s->buckets = buckets ? buckets : 1;
    size_t n = (size_t)GFXHOST__SCHED_CLASSES * s->buckets;
    s->head = gfxhost__calloc(NULL, n, sizeof *s->head);
    s->tail = gfxhost__calloc(NULL, n, sizeof *s->tail);
    s->deficit = gfxhost__calloc(NULL, n, sizeof *s->deficit);
    if (!s->head || !s->tail || !s->deficit) {
        gfxhost__free(s->head), gfxhost__free(s->tail), gfxhost__free(s->deficit);
        memset(s, 0, sizeof *s);
        return -1;
    }
    pthread_mutex_init(&s->lock, NULL);
    pthread_cond_init(&s->work, NULL);
    pthread_cond_init(&s->idle, NULL);
    return 0;
}

GfxhostJob *gfxhost__job_new(GfxhostInstance *inst, uint32_t kind, uint32_t cls, uint32_t bucket) {
    GfxhostJob *j = gfxhost__calloc(&inst->fs, 1, sizeof *j);
    if (!j) return NULL;
    j->kind = kind < GFXHOST__JK_COUNT ? kind : GFXHOST__JK_TEST;
    j->cls = cls >= GFXHOST_JOB_CRITICAL && cls <= GFXHOST_JOB_BACKGROUND ? cls : GFXHOST_JOB_BACKGROUND;
    j->bucket = bucket;
    return j;
}

static void job_free(GfxhostInstance *inst, GfxhostJob *j) {
    if (j->drop) j->drop(inst, j);
    gfxhost__free(j);
}

static uint32_t hidx(uint32_t kind, uint64_t key) {
    uint64_t h = (key ^ ((uint64_t)kind << 56)) * 0x9E3779B97F4A7C15ull;
    return (uint32_t)(h >> 54) % GFXHOST__SCHED_HASH;
}
static GfxhostJob *hash_find(GfxhostSched *s, uint32_t kind, uint64_t key) {
    for (GfxhostJob *j = s->hash[hidx(kind, key)]; j; j = j->hnext)
        if (j->kind == kind && j->key == key) return j;
    return NULL;
}
static void hash_del(GfxhostSched *s, GfxhostJob *j) {
    if (!j->key) return;
    GfxhostJob **p = &s->hash[hidx(j->kind, j->key)];
    while (*p && *p != j) p = &(*p)->hnext;
    if (*p) *p = j->hnext;
    j->hnext = NULL;
}

static GfxhostJob **headp(GfxhostSched *s, uint32_t cls, uint32_t b) { return &s->head[CI(cls) * s->buckets + b]; }
static GfxhostJob **tailp(GfxhostSched *s, uint32_t cls, uint32_t b) { return &s->tail[CI(cls) * s->buckets + b]; }

static void list_add(GfxhostSched *s, GfxhostJob *j) {
    GfxhostJob **h = headp(s, j->cls, j->bucket), **t = tailp(s, j->cls, j->bucket);
    j->next = NULL;
    j->prev = *t;
    if (*t) (*t)->next = j;
    else *h = j;
    *t = j;
    s->depth[CI(j->cls)]++;
}
static void list_del(GfxhostSched *s, GfxhostJob *j) {
    GfxhostJob **h = headp(s, j->cls, j->bucket), **t = tailp(s, j->cls, j->bucket);
    if (j->prev) j->prev->next = j->next;
    else *h = j->next;
    if (j->next) j->next->prev = j->prev;
    else *t = j->prev;
    j->prev = j->next = NULL;
    s->depth[CI(j->cls)]--;
}

static uint64_t estimate(const GfxhostSched *s, const GfxhostJob *j) {
    const GfxhostSchedKind *k = &s->kinds[j->kind];
    if (j->kind != GFXHOST__JK_TEST && k->runs >= 16) return k->avg_us ? k->avg_us : 1;
    uint64_t a = j->amount;
    switch (j->kind) {
    case GFXHOST__JK_TRANSLATE: return 50 + a / 2;
    case GFXHOST__JK_PREWARM:
    case GFXHOST__JK_PIPELINE: return 2000 * (a ? a : 1);
    case GFXHOST__JK_IO: return a / 10 + 200;
    default: return a ? a : 1;
    }
}

int gfxhost__sched_push(GfxhostInstance *inst, GfxhostSched *s, GfxhostJob *j) {
    if (j->bucket >= s->buckets) j->bucket = 0;
    pthread_mutex_lock(&s->lock);
    if (s->stopping) {
        pthread_mutex_unlock(&s->lock);
        job_free(inst, j);
        return -1;
    }
    uint64_t now = gfxhost__now_ns(inst);
    GfxhostJob *q = j->key ? hash_find(s, j->kind, j->key) : NULL;
    if (q) {   // merged: the queued one keeps the higher class (a lower number), and its place in the wait
        if (j->cls < q->cls) {
            list_del(s, q);
            q->cls = j->cls;
            q->class_ns = now;
            list_add(s, q);
        }
        s->coalesced[CI(q->cls)]++;
        pthread_mutex_unlock(&s->lock);
        job_free(inst, j);
        return 0;
    }
    j->cost_us = estimate(s, j);
    j->queued_ns = j->class_ns = now;
    list_add(s, j);
    if (j->key) {
        uint32_t h = hidx(j->kind, j->key);
        j->hnext = s->hash[h];
        s->hash[h] = j;
    }
    pthread_cond_signal(&s->work);
    pthread_mutex_unlock(&s->lock);
    return 1;
}

// Aging: a job waiting longer than its class's limit since it entered the class moves up one class. Lists
// are FIFO by class_ns (pushes and moves append with "now"), so only heads need checking.
static void age(GfxhostSched *s, uint64_t now) {
    static const uint32_t from[2] = { GFXHOST_JOB_VISIBLE, GFXHOST_JOB_BACKGROUND };
    static const uint64_t limit[2] = { GFXHOST__AGE_VISIBLE_NS, GFXHOST__AGE_UP_NS };
    for (int k = 0; k < 2; k++)   // VISIBLE first, so a job ages at most one class per pass
        for (uint32_t b = 0; b < s->buckets; b++) {
            GfxhostJob *h;
            while ((h = *headp(s, from[k], b)) && now - h->class_ns > limit[k]) {
                list_del(s, h);
                s->aged_up[CI(from[k])]++;
                h->cls = from[k] - 1;
                h->class_ns = now;
                list_add(s, h);
            }
        }
}

static int eligible(const GfxhostSched *s, const GfxhostJob *h, uint32_t n) {
    return h && !(h->io && n >= 2 && s->running_io >= n - 1);
}

// deficit round-robin within one class: the bucket at the cursor serves while its credit covers the head's cost,
// then the cursor moves on and the next bucket with an eligible head gains one quantum
static GfxhostJob *drr_pick(GfxhostSched *s, uint32_t cls, uint32_t n) {
    uint32_t nb = s->buckets, any = 0;
    for (uint32_t b = 0; b < nb; b++) any |= eligible(s, *headp(s, cls, b), n);
    if (!any) return NULL;
    uint64_t *def = &s->deficit[CI(cls) * nb];
    uint32_t b = s->cursor[CI(cls)];
    for (;;) {
        GfxhostJob *h = *headp(s, cls, b);
        if (!h) def[b] = 0;
        else if (eligible(s, h, n) && def[b] >= h->cost_us) {
            def[b] -= h->cost_us;
            s->cursor[CI(cls)] = b;
            return h;
        }
        b = (b + 1) % nb;
        h = *headp(s, cls, b);
        if (eligible(s, h, n)) def[b] += h->cost_us > GFXHOST__DRR_QUANTUM_US * 64 ? h->cost_us : GFXHOST__DRR_QUANTUM_US;
    }
}

static GfxhostJob *pick(GfxhostInstance *inst, GfxhostSched *s, uint32_t w, uint32_t n) {
    age(s, gfxhost__now_ns(inst));
    for (uint32_t cls = GFXHOST_JOB_CRITICAL; cls <= GFXHOST_JOB_BACKGROUND; cls++) {
        if (n >= 2 && w == 0 && cls != GFXHOST_JOB_CRITICAL) break;   // the reserved worker
        GfxhostJob *j = drr_pick(s, cls, n);
        if (j) return j;
    }
    return NULL;
}

GfxhostJob *gfxhost__sched_take(GfxhostInstance *inst, GfxhostSched *s, uint32_t w, uint32_t n, int wait) {
    pthread_mutex_lock(&s->lock);
    for (;;) {
        if (s->stopping) break;
        GfxhostJob *j = pick(inst, s, w, n ? n : 1);
        if (j) {
            list_del(s, j);
            hash_del(s, j);
            if (j->stale && j->stale(inst, j)) {   // dropped before it runs, counted
                s->dropped_stale[CI(j->cls)]++;
                pthread_mutex_unlock(&s->lock);
                job_free(inst, j);
                pthread_mutex_lock(&s->lock);
                continue;
            }
            uint64_t now = gfxhost__now_ns(inst), waited = now - j->queued_ns;
            uint32_t c = CI(j->cls);
            s->started[c]++;
            s->running[c]++;
            s->running_total++;
            if (j->io) s->running_io++;
            s->wait_total[c] += waited;
            if (waited > s->wait_max[c]) s->wait_max[c] = waited;
            j->queued_ns = now;   // from here: the start time, for the measured cost
            pthread_mutex_unlock(&s->lock);
            return j;
        }
        if (!wait) break;
        pthread_cond_wait(&s->work, &s->lock);
    }
    pthread_mutex_unlock(&s->lock);
    return NULL;
}

void gfxhost__sched_exec(GfxhostInstance *inst, GfxhostSched *s, GfxhostJob *j, uint32_t worker_index) {
    if (j->run) j->run(inst, j, worker_index);
    uint64_t us = (gfxhost__now_ns(inst) - j->queued_ns) / 1000;
    pthread_mutex_lock(&s->lock);
    uint32_t c = CI(j->cls);
    s->running[c]--;
    s->running_total--;
    if (j->io) s->running_io--;
    GfxhostSchedKind *k = &s->kinds[j->kind];
    k->avg_us = k->runs < 16 ? (k->avg_us * k->runs + us) / (k->runs + 1) : (k->avg_us * 15 + us) / 16;
    k->runs++;
    pthread_cond_broadcast(&s->idle);
    if (j->io) pthread_cond_broadcast(&s->work);   // an I/O slot is free again
    pthread_mutex_unlock(&s->lock);
    job_free(inst, j);
}

uint32_t gfxhost__sched_run(GfxhostInstance *inst, GfxhostSched *s, uint32_t max) {
    uint32_t ran = 0;
    while (!max || ran < max) {
        GfxhostJob *j = gfxhost__sched_take(inst, s, 0, 1, 0);
        if (!j) break;
        gfxhost__sched_exec(inst, s, j, 0);
        ran++;
    }
    return ran;
}

uint64_t gfxhost__sched_depth(GfxhostSched *s, uint64_t depth[3]) {
    pthread_mutex_lock(&s->lock);
    uint64_t t = 0;
    for (uint32_t c = 0; c < GFXHOST__SCHED_CLASSES; c++) {
        if (depth) depth[c] = s->depth[c];
        t += s->depth[c];
    }
    pthread_mutex_unlock(&s->lock);
    return t;
}

static void drop_all(GfxhostInstance *inst, GfxhostSched *s) {
    for (;;) {
        GfxhostJob *j = NULL;
        pthread_mutex_lock(&s->lock);
        for (uint32_t i = 0; i < GFXHOST__SCHED_CLASSES * s->buckets && !j; i++) j = s->head[i];
        if (j) list_del(s, j), hash_del(s, j);
        pthread_mutex_unlock(&s->lock);
        if (!j) return;
        job_free(inst, j);
    }
}

void gfxhost__sched_stop(GfxhostInstance *inst, GfxhostSched *s) {
    if (!s->head) return;
    pthread_mutex_lock(&s->lock);
    s->stopping = 1;
    pthread_cond_broadcast(&s->work);
    pthread_mutex_unlock(&s->lock);
    drop_all(inst, s);
}

void gfxhost__sched_fini(GfxhostInstance *inst, GfxhostSched *s) {
    if (!s->head) return;
    drop_all(inst, s);
    pthread_cond_destroy(&s->work);
    pthread_cond_destroy(&s->idle);
    pthread_mutex_destroy(&s->lock);
    gfxhost__free(s->head), gfxhost__free(s->tail), gfxhost__free(s->deficit);
    memset(s, 0, sizeof *s);
}
