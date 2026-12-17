// tools/rec/hhrec_tap.c: see hhrec_tap.h. SPDX-License-Identifier: MIT
#define _GNU_SOURCE 1
#include "hhrec_tap.h"
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include "hhrec.h"

#define TAP_MAX_OBJ 4096
static struct { uint32_t id; char name[64]; } tap_obj[TAP_MAX_OBJ];
static uint32_t tap_nobj;
static pthread_mutex_t tap_lock = PTHREAD_MUTEX_INITIALIZER;
static void *(*tap_orig)(void *, uint64_t, uint64_t, int);
static void *tap_ctx;
static _Thread_local int tl_active;                      // inside a recorded request on this thread
static _Thread_local uint64_t tl_skip[32];               // the request's own buffer addresses (recorded as IPC buffers)
static _Thread_local int tl_nskip;

static void *tap_g2h(void *ctx, uint64_t a, uint64_t size, int write) {
    void *p = tap_orig(ctx, a, size, write);
    if (p && tl_active) {
        for (int i = 0; i < tl_nskip; i++)
            if (tl_skip[i] == a) return p;
        hhrec_mem(a, p, size);
    }
    return p;
}
void syshost__tap_create(SyshostHost *host) {
    if (!hhrec_on() || tap_orig) return;
    tap_orig = host->g2h, tap_ctx = host->ctx;
    host->g2h = tap_g2h;
    hhrec_meta("tap", "syshost recorder tap (IPC + guest memory read by the audio services)");
}
static const char *tap_name(uint32_t id) {
    const char *n = NULL;
    pthread_mutex_lock(&tap_lock);
    for (uint32_t i = 0; i < tap_nobj; i++)
        if (tap_obj[i].id == id) n = tap_obj[i].name;
    pthread_mutex_unlock(&tap_lock);
    return n;
}
static void tap_add(uint32_t id, const char *name) {
    pthread_mutex_lock(&tap_lock);
    if (tap_nobj < TAP_MAX_OBJ) {
        tap_obj[tap_nobj].id = id;
        snprintf(tap_obj[tap_nobj].name, sizeof tap_obj[0].name, "%s", name);
        tap_nobj++;
    }
    pthread_mutex_unlock(&tap_lock);
}
void syshost__tap_open(uint32_t id, const char *name) { tap_add(id, name); }

static void bufs(HhrecIpc *hr, const SyshostBuf *b, int n, char kind, int phase) {
    for (int i = 0; i < n; i++) {
        const void *h = b[i].addr ? tap_orig(tap_ctx, b[i].addr, b[i].size, 0) : NULL;
        hhrec_ipc_buf(hr, kind, i, b[i].addr, h, b[i].size, phase);
    }
}
int syshost__tap_request(SyshostInstance *inst, uint32_t object, const SyshostReq *req, SyshostResp *resp,
                         int (*real)(SyshostInstance *, uint32_t, const SyshostReq *, SyshostResp *)) {
    const char *name = tap_orig && req && req->size >= sizeof *req ? tap_name(object) : NULL;
    HhrecIpc *hr = name && hhrec_on() ? hhrec_ipc_begin((const void *)(uintptr_t)object, name, req->type, req->cmd, req->data,
                                                        req->data_size, req->ncopy, req->nmove) : NULL;
    if (!hr) return real(inst, object, req, resp);
    int was = tl_active, nskip = tl_nskip;
    bufs(hr, req->x, req->nx, 'x', 0);
    bufs(hr, req->a, req->na, 'a', 0);
    for (int i = 0; i < req->nx && tl_nskip < 32; i++) tl_skip[tl_nskip++] = req->x[i].addr;
    for (int i = 0; i < req->na && tl_nskip < 32; i++) tl_skip[tl_nskip++] = req->a[i].addr;
    for (int i = 0; i < req->nb && tl_nskip < 32; i++) tl_skip[tl_nskip++] = req->b[i].addr;
    for (int i = 0; i < req->nc && tl_nskip < 32; i++) tl_skip[tl_nskip++] = req->c[i].addr;
    tl_active = 1;
    int rc = real(inst, object, req, resp);
    tl_active = was, tl_nskip = nskip;
    bufs(hr, req->b, req->nb, 'b', 1);
    bufs(hr, req->c, req->nc, 'c', 1);
    const void *objs[8];
    const char *names[8];
    char nm[8][64];
    int n = rc == SYSHOST_OK ? resp->nobjects : 0;
    for (int i = 0; i < n && i < 8; i++) {
        objs[i] = (const void *)(uintptr_t)resp->objects[i];
        snprintf(nm[i], sizeof nm[i], "obj%u", resp->objects[i]);
        names[i] = nm[i];
        tap_add(resp->objects[i], nm[i]);
    }
    hhrec_ipc_end(hr, rc == SYSHOST_OK ? resp->result : 0xFFFFFFFFu, resp->data, resp->data_size, resp->ncopy, resp->nmove, objs, names,
                  n < 8 ? n : 8);
    return rc;
}
