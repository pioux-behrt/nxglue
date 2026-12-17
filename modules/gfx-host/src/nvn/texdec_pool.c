// SPDX-License-Identifier: MIT
// texdec_pool.c: worker threads for the CPU block decodes (texdec_pool.h).
#ifndef _GNU_SOURCE
#define _GNU_SOURCE  // (pthread_setname_np)
#endif
#include "texdec_pool.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static pthread_mutex_t q_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t q_cv = PTHREAD_COND_INITIALIZER;     // a strip was queued
static pthread_cond_t done_cv;  // a job's last strip finished (CLOCK_MONOTONIC: tdp_wait_until)
static TdpPart *q_head, *q_tail;
static int n_threads;
static pthread_t threads[TDP_MAX_THREADS];
static TdpStats st;

static void run_part(TdpPart *p) {
    TdpJob *j = p->job;
    const TexDec *d = &j->dc;
    uint64_t brow = (uint64_t)((j->w + d->bw - 1) / d->bw) * d->bpb;
    uint64_t t0 = texdec_now_ns();
    texdec_decode_part(d, j->blocks + p->z * j->bslice + (uint64_t)(p->y0 / d->bh) * brow, j->w, p->y1 - p->y0,
                       j->out + p->z * j->slice + texdec_out_offset(d, j->w, p->y0));
    uint64_t t1 = texdec_now_ns();
    __atomic_fetch_add(&j->ns, t1 - t0, __ATOMIC_RELAXED);
    if (__atomic_sub_fetch(&j->parts_left, 1, __ATOMIC_ACQ_REL) == 0) {
        j->t_done = t1;
        pthread_mutex_lock(&q_lock);  // (under the lock: a waiter that just saw parts_left != 0 is in its wait already)
        pthread_cond_broadcast(&done_cv);
        pthread_mutex_unlock(&q_lock);
    }
}

static TdpPart *pop_locked(void) {
    TdpPart *p = q_head;
    if (p) { q_head = p->next; if (!q_head) q_tail = NULL; }
    return p;
}

static void *worker(void *arg) {
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&q_lock);
        while (!q_head) pthread_cond_wait(&q_cv, &q_lock);
        TdpPart *p = pop_locked();
        pthread_mutex_unlock(&q_lock);
        run_part(p);
    }
    return NULL;
}

int tdp_start(int n) {
    pthread_mutex_lock(&q_lock);
    if (!n_threads) {
        pthread_condattr_t ca;
        pthread_condattr_init(&ca);
        pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
        pthread_cond_init(&done_cv, &ca);
        pthread_condattr_destroy(&ca);
        if (n < 1) n = 1;
        if (n > TDP_MAX_THREADS) n = TDP_MAX_THREADS;
        for (int i = 0; i < n; i++) {
            pthread_attr_t a;
            pthread_attr_init(&a);
            pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
            if (pthread_create(&threads[n_threads], &a, worker, NULL) == 0) {
#ifdef __linux__
                pthread_setname_np(threads[n_threads], "nvnh-texdec");
#endif
                n_threads++;
            }
            pthread_attr_destroy(&a);
        }
    }
    int r = n_threads;
    pthread_mutex_unlock(&q_lock);
    return r;
}

int tdp_threads(void) { return __atomic_load_n(&n_threads, __ATOMIC_ACQUIRE); }

TdpJob *tdp_job_new(const TexDec *dc, uint8_t *blocks, uint32_t w, uint32_t h, uint32_t nd, uint64_t bslice) {
    size_t jcap;
    TdpJob *j = tdp_buf_get(sizeof *j, &jcap);
    memset(j, 0, sizeof *j);
    j->job_cap = jcap;
    j->dc = *dc;
    j->blocks = blocks;
    j->w = w, j->h = h, j->nd = nd ? nd : 1, j->bslice = bslice;
    j->slice = texdec_out_size(dc, w, h);
    j->out = tdp_buf_get(j->slice * j->nd ? j->slice * j->nd : 1, &j->out_cap);
    // strips: whole block rows, about TDP_STRIP_TEXELS each
    uint32_t rows = (uint32_t)(TDP_STRIP_TEXELS / (w ? w : 1)) / dc->bh * dc->bh;
    if (rows < dc->bh) rows = dc->bh;
    uint32_t per = (h + rows - 1) / rows;
    if (!per) per = 1;
    j->nparts = per * j->nd;
    j->parts = tdp_buf_get((size_t)j->nparts * sizeof *j->parts, &j->parts_cap);
    memset(j->parts, 0, (size_t)j->nparts * sizeof *j->parts);
    uint32_t k = 0;
    for (uint32_t z = 0; z < j->nd; z++)
        for (uint32_t y = 0; y < (h ? h : 1); y += rows) {
            TdpPart *p = &j->parts[k++];
            p->job = j, p->z = z, p->y0 = y, p->y1 = y + rows < h ? y + rows : h;
        }
    j->nparts = k;
    j->parts_left = k;
    return j;
}

void tdp_submit(TdpJob *j) {
    j->t_submit = texdec_now_ns();
    if (!j->nparts) { j->t_done = j->t_submit; return; }
    pthread_mutex_lock(&q_lock);
    for (uint32_t i = 0; i < j->nparts; i++) {
        TdpPart *p = &j->parts[i];
        p->next = NULL;
        if (q_tail) q_tail->next = p; else q_head = p;
        q_tail = p;
    }
    st.jobs++;
    st.parts += j->nparts;
    if (j->nparts > 1) pthread_cond_broadcast(&q_cv); else pthread_cond_signal(&q_cv);
    pthread_mutex_unlock(&q_lock);
}

bool tdp_done(const TdpJob *j) { return __atomic_load_n(&j->parts_left, __ATOMIC_ACQUIRE) == 0; }

bool tdp_help_one(void) {
    pthread_mutex_lock(&q_lock);
    TdpPart *p = pop_locked();
    if (p) st.helped++;
    pthread_mutex_unlock(&q_lock);
    if (!p) return false;
    run_part(p);
    return true;
}

void tdp_wait(TdpJob *j) {
    while (!tdp_done(j)) {
        if (tdp_help_one()) continue;  // (strips of this job or of older ones: FIFO)
        pthread_mutex_lock(&q_lock);
        while (!tdp_done(j) && !q_head) pthread_cond_wait(&done_cv, &q_lock);
        pthread_mutex_unlock(&q_lock);
    }
}

void tdp_job_free(TdpJob *j) {
    if (!j) return;
    texdec_stat_add(j->dc.kind, (uint64_t)j->w * j->h * j->nd, __atomic_load_n(&j->ns, __ATOMIC_RELAXED));
    if (j->blocks_cap) tdp_buf_put(j->blocks, j->blocks_cap);
    else free(j->blocks);
    tdp_buf_put(j->out, j->out_cap);
    tdp_buf_put(j->parts, j->parts_cap);
    tdp_buf_put(j, j->job_cap);
}

TdpStats tdp_stats(void) {
    pthread_mutex_lock(&q_lock);
    TdpStats s = st;
    pthread_mutex_unlock(&q_lock);
    return s;
}

bool tdp_wait_until(TdpJob *j, uint64_t deadline_ns) {
    while (!tdp_done(j)) {
        if (texdec_now_ns() >= deadline_ns) return false;
        if (tdp_help_one()) continue;
        struct timespec ts = {(time_t)(deadline_ns / 1000000000ull), (long)(deadline_ns % 1000000000ull)};
        pthread_mutex_lock(&q_lock);
        // (texdec_now_ns is CLOCK_MONOTONIC: the condition variable is set to it in tdp_start)
        if (!tdp_done(j) && !q_head) pthread_cond_timedwait(&done_cv, &q_lock, &ts);
        pthread_mutex_unlock(&q_lock);
    }
    return true;
}

// ---- reused buffers (tdp_buf_get / tdp_buf_put): a small best-fit cache under its own lock
static pthread_mutex_t buf_lock = PTHREAD_MUTEX_INITIALIZER;
static struct { void *p; size_t cap; } buf_c[TDP_BUF_SLOTS];
static int buf_n;
static uint64_t buf_bytes;
static TdpBufStats buf_st;
void *tdp_buf_get(size_t n, size_t *cap) {
    if (!n) n = 1;
    pthread_mutex_lock(&buf_lock);
    buf_st.gets++;
    size_t r = (n + 4095) & ~(size_t)4095;   // (page multiples: neighbouring sizes share a buffer)
    int best = -1;
    for (int i = 0; i < buf_n; i++)
        if (buf_c[i].cap >= n && buf_c[i].cap <= 2 * r && (best < 0 || buf_c[i].cap < buf_c[best].cap)) best = i;
    void *p = NULL;
    if (best >= 0) {
        p = buf_c[best].p, *cap = buf_c[best].cap;
        buf_bytes -= buf_c[best].cap;
        buf_c[best] = buf_c[--buf_n];
        buf_st.hits++;
    }
    buf_st.kept = (uint64_t)buf_n, buf_st.bytes = buf_bytes;
    pthread_mutex_unlock(&buf_lock);
    if (p) return p;
    *cap = r;
    return malloc(r);
}
void tdp_buf_put(void *p, size_t cap) {
    if (!p) return;
    pthread_mutex_lock(&buf_lock);
    buf_st.puts++;
    bool keep = buf_n < TDP_BUF_SLOTS && buf_bytes + cap <= TDP_BUF_KEEP;
    if (keep) buf_c[buf_n].p = p, buf_c[buf_n].cap = cap, buf_n++, buf_bytes += cap;
    buf_st.kept = (uint64_t)buf_n, buf_st.bytes = buf_bytes;
    pthread_mutex_unlock(&buf_lock);
    if (!keep) free(p);
}
TdpBufStats tdp_buf_stats(void) {
    pthread_mutex_lock(&buf_lock);
    TdpBufStats s = buf_st;
    pthread_mutex_unlock(&buf_lock);
    return s;
}
