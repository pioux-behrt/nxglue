// The SVC / IPC record (TRACE_SVC=<path>; format: include/nxglue_rt_trace.h, CONTRACTS 11). One record per SVC
// (registers in and out) and per IPC request (the session's name, the raw request and response bytes), written
// under one lock in the order they finish. Off unless the knob names a file: the SVC path then tests one flag.
// SPDX-License-Identifier: MIT
#include "internal.h"
#include "nxglue_rt_trace.h"

int nxrt_trace_on;
int nxrt_trace_sdk_records;   // set before nxrt_trace_open: the file says version 2 (SDK records may follow)
static FILE *tf;
static uint64_t t0;
static pthread_mutex_t tlock = PTHREAD_MUTEX_INITIALIZER;   // (leaf)

void nxrt_trace_open(const char *path) {
    pthread_mutex_lock(&tlock);
    if (!tf && (tf = fopen(path, "wb"))) {
        NxrtTraceHeader h;
        memset(&h, 0, sizeof h);
        memcpy(h.magic, NXRT_TRACE_MAGIC, 8);
        h.version = nxrt_trace_sdk_records ? 2u : 1u;   // (no SDK records: readers of version 1 still read it)
        h.header_size = sizeof h;
        h.title_id = nxrt_k.prof.title_id;
        t0 = h.start_ns = nxrt_now();
        h.layout = nxrt_k.prof.layout;
        h.guest_bits = nxrt_k.prof.guest_bits;
        h.flags = nxrt_k.prof.flags;
        fwrite(&h, sizeof h, 1, tf);
        nxrt_trace_on = 1;
        LOG("[trace] recording SVCs and IPC to %s\n", path);
    } else if (!tf) LOG("[trace] cannot write %s: no record\n", path);
    pthread_mutex_unlock(&tlock);
}

void nxrt_trace_close(void) {
    pthread_mutex_lock(&tlock);
    if (tf) fclose(tf);
    tf = NULL;
    nxrt_trace_on = 0;
    pthread_mutex_unlock(&tlock);
}

static void head(NxrtTraceRec *r, uint32_t kind, uint32_t len) {
    r->kind = kind;
    r->len = len;
    r->thread = nxrt_cur ? nxrt_cur->id : 0;
    r->t_ns = nxrt_now() - t0;
}

void nxrt_trace_svc(uint32_t imm, uint64_t pc, const uint64_t in[8], const uint64_t out[8]) {
    NxrtTraceSvc r;
    memset(&r, 0, sizeof r);
    head(&r.h, NXRT_TRACE_SVC, sizeof r);
    r.imm = imm;
    r.pc = pc;
    memcpy(r.in, in, sizeof r.in);
    memcpy(r.out, out, sizeof r.out);
    pthread_mutex_lock(&tlock);
    if (tf) fwrite(&r, sizeof r, 1, tf);
    pthread_mutex_unlock(&tlock);
}

void nxrt_trace_ipc(uint32_t handle, const char *name, uint32_t result, const void *req, uint32_t req_len, const void *resp, uint32_t resp_len) {
    NxrtTraceIpc r;
    memset(&r, 0, sizeof r);
    uint32_t body = (req_len + resp_len + 7) & ~7u;
    head(&r.h, NXRT_TRACE_IPC, (uint32_t)sizeof r + body);
    r.handle = handle;
    r.result = result;
    r.req_len = req_len;
    r.resp_len = resp_len;
    snprintf(r.name, sizeof r.name, "%s", name ? name : "?");
    static const uint8_t zero[8];
    pthread_mutex_lock(&tlock);
    if (tf) {
        fwrite(&r, sizeof r, 1, tf);
        fwrite(req, 1, req_len, tf);
        fwrite(resp, 1, resp_len, tf);
        fwrite(zero, 1, body - req_len - resp_len, tf);
    }
    pthread_mutex_unlock(&tlock);
}

void nxrt_trace_sdk(uint64_t name_hash, const char *sig, const uint64_t x[8], const uint64_t v[8], uint64_t result,
                    const void *in, uint32_t in_len, const void *out, uint32_t out_len) {
    NxrtTraceSdk r;
    memset(&r, 0, sizeof r);
    uint32_t body = (in_len + out_len + 7) & ~7u;
    head(&r.h, NXRT_TRACE_SDK, (uint32_t)sizeof r + body);
    r.name_hash = name_hash;
    if (sig) snprintf(r.sig, sizeof r.sig, "%s", sig);
    if (x) memcpy(r.x, x, sizeof r.x);
    if (v) memcpy(r.v, v, sizeof r.v);
    r.result = result;
    r.in_len = in_len;
    r.out_len = out_len;
    static const uint8_t zero[8];
    pthread_mutex_lock(&tlock);
    if (tf && nxrt_trace_sdk_records) {
        fwrite(&r, sizeof r, 1, tf);
        if (in_len) fwrite(in, 1, in_len, tf);
        if (out_len) fwrite(out, 1, out_len, tf);
        fwrite(zero, 1, body - in_len - out_len, tf);
    }
    pthread_mutex_unlock(&tlock);
}
