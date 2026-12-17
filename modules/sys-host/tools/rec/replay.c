// tools/rec/replay.c: see replay.h. SPDX-License-Identifier: MIT
#define _GNU_SOURCE 1
#include "replay.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hhrec.h"

#define MAX_OBJ 65536
#define NO_OBJ 0xFFFFFFFFu

static int masked(const ReplayOptions *o, const HhrecRecord *r, char where, int index, uint32_t off) {
    for (int i = 0; o && i < o->nmasks; i++) {
        const ReplayMask *m = &o->masks[i];
        if (m->cmd != r->cmd || m->where != where || (where != 'r' && m->index != index)) continue;
        if (strcmp(m->root, r->root) || strcmp(m->name, r->name)) continue;
        if (off >= m->off && off < m->off + m->len) return 1;
    }
    return 0;
}
// first differing offset not masked, or -1
static long first_diff(const ReplayOptions *o, const HhrecRecord *r, char where, int index, const uint8_t *a,
                       const uint8_t *b, uint64_t n) {
    for (uint64_t i = 0; i < n; i++)
        if (a[i] != b[i] && !masked(o, r, where, index, (uint32_t)i)) return (long)i;
    return -1;
}
static int has_masks_for(const ReplayOptions *o, const HhrecRecord *r, char where, int index) {
    for (int i = 0; o && i < o->nmasks; i++)
        if (o->masks[i].cmd == r->cmd && o->masks[i].where == where && (where == 'r' || o->masks[i].index == index) &&
            !strcmp(o->masks[i].root, r->root) && !strcmp(o->masks[i].name, r->name)) return 1;
    return 0;
}

int replay_parse_mask(const char *s, ReplayMask *m) {
    memset(m, 0, sizeof *m);
    char where[16];
    unsigned cmd, off, len;
    // (names may contain ':', e.g. "audren:u": split from the right)
    const char *p[5];
    int n = 0;
    for (const char *q = s + strlen(s); q > s && n < 5;) {
        q--;
        if (*q == ':') p[n++] = q;
    }
    if (n < 5) return -1;
    // p[0] = before len, p[1] = before off, p[2] = before where, p[3] = before cmd, p[4] = between root and name
    if (sscanf(p[0] + 1, "%u", &len) != 1 || sscanf(p[1] + 1, "%u", &off) != 1) return -1;
    if (sscanf(p[3] + 1, "%u", &cmd) != 1) return -1;
    snprintf(where, sizeof where, "%.*s", (int)(p[1] - p[2] - 1), p[2] + 1);
    snprintf(m->name, sizeof m->name, "%.*s", (int)(p[3] - p[4] - 1), p[4] + 1);
    // root: everything before p[4]; a root like "audren:u" has its own ':' - the name never does (port object names)
    snprintf(m->root, sizeof m->root, "%.*s", (int)(p[4] - s), s);
    m->cmd = cmd, m->off = off, m->len = len;
    if (where[0] == 'r' && !where[1]) m->where = 'r';
    else if ((where[0] == 'b' || where[0] == 'c') && where[1]) m->where = where[0], m->index = atoi(where + 1);
    else return -1;
    return 0;
}

static void note(ReplayStats *st, const ReplayOptions *o, long *reported, const char *fmt, const HhrecRecord *r, long a, long b) {
    char line[256];
    snprintf(line, sizeof line, fmt, (unsigned long long)r->seq, r->root, r->name, r->cmd, a, b);
    if (!st->first_diff[0]) snprintf(st->first_diff, sizeof st->first_diff, "%s", line);
    long max = o && o->max_report ? o->max_report : 10;
    if ((o && o->verbose) || *reported < max) printf("  differ: %s\n", line);
    (*reported)++;
}

int replay_file(const char *path, const ReplayTarget *t, FakeHost *mem, const ReplayOptions *o, ReplayStats *st) {
    memset(st, 0, sizeof *st);
    st->reply_hash = HHREC_FNV_SEED;
    HhrecReader rd;
    if (hhrec_read_open(&rd, path) != 0) { snprintf(st->first_diff, sizeof st->first_diff, "%s", rd.error); return -1; }
    uint32_t *map = (uint32_t *)calloc(MAX_OBJ, sizeof *map);   // recorded id -> target id; 0 unknown, NO_OBJ unavailable
    SyshostResp *resp = (SyshostResp *)malloc(sizeof *resp);
    HhrecRecord *r = (HhrecRecord *)malloc(sizeof *r);
    long reported = 0;
    int rc = 0, k;
    if (!map || !resp || !r) { rc = -1; goto out; }
    while ((k = hhrec_read_next(&rd, r)) == 1) {
        st->records++;
        if (r->kind == HHREC_META) { st->meta++; continue; }
        if (r->kind == HHREC_PCM) { st->pcm++; continue; }
        if (r->kind == HHREC_SHM) { st->shm++; continue; }
        if (r->kind == HHREC_MEM) {
            st->mem++;
            if (t->mem) t->mem(t->ctx, r->addr, r->stored, r->bytes);
            continue;
        }
        st->ipc++;
        if (o && o->only_root && strncmp(r->root, o->only_root, strlen(o->only_root)) != 0) { st->skipped++; continue; }
        if (r->obj >= MAX_OBJ) { st->skipped++; continue; }
        if (!map[r->obj]) {
            if (strcmp(r->name, r->root) == 0) {
                uint32_t id = t->open(t->ctx, r->root);
                map[r->obj] = id ? id : NO_OBJ;
            } else {
                map[r->obj] = NO_OBJ;   // (a child the target never returned)
            }
        }
        if (map[r->obj] == NO_OBJ) {
            if (strcmp(r->name, r->root) == 0) st->unimplemented++;
            else st->skipped++;
            continue;
        }
        // rebuild the request
        uint64_t mark = mem->arena_used;
        SyshostReq q;
        memset(&q, 0, sizeof q);
        q.size = sizeof q, q.type = r->type, q.cmd = r->cmd, q.data = r->req, q.data_size = r->req_size;
        q.ncopy = r->ncopy_in, q.nmove = r->nmove_in;
        uint8_t *outp[HHREC_MAX_BUFS] = { 0 };
        int bad = 0;
        for (int i = 0; i < r->nbuf; i++) {
            HhrecBuf *b = &r->buf[i];
            SyshostBuf *arr = b->kind == 'x' ? q.x : b->kind == 'a' ? q.a : b->kind == 'b' ? q.b : b->kind == 'c' ? q.c : NULL;
            int *cnt = b->kind == 'x' ? &q.nx : b->kind == 'a' ? &q.na : b->kind == 'b' ? &q.nb : &q.nc;
            if (!arr || b->index >= 8) { bad = 1; break; }
            uint64_t ga = 0;
            uint8_t *h = b->size ? (uint8_t *)fake_guest_alloc(mem, b->size, &ga) : NULL;
            if (b->size && !h) { bad = 1; break; }
            if (h) memset(h, 0, (size_t)b->size);
            if (h && b->phase == 0) {
                memcpy(h, b->bytes, b->stored);
                if (b->stored < b->size) st->truncated++;
            }
            if (b->phase == 1) outp[i] = h;
            arr[b->index].addr = ga, arr[b->index].size = b->size;
            if (*cnt < b->index + 1) *cnt = b->index + 1;
        }
        if (bad) { st->skipped++; mem->arena_used = mark; continue; }
        memset(resp, 0, sizeof *resp);
        resp->size = sizeof *resp;
        int hr = t->request(t->ctx, map[r->obj], &q, resp);
        st->compared++;
        {
            uint32_t res = hr == SYSHOST_OK ? resp->result : 0xFFFFFFFEu, nd = hr == SYSHOST_OK ? resp->data_size : 0;
            st->reply_hash = hhrec_fnv(st->reply_hash, &res, sizeof res);
            st->reply_hash = hhrec_fnv(st->reply_hash, &nd, sizeof nd);
            if (nd) st->reply_hash = hhrec_fnv(st->reply_hash, resp->data, nd < sizeof resp->data ? nd : sizeof resp->data);
            for (int i = 0; i < r->nbuf; i++)
                if (r->buf[i].phase == 1 && outp[i]) st->reply_hash = hhrec_fnv(st->reply_hash, outp[i], (size_t)r->buf[i].size);
        }
        int same = 1;
        if (hr != SYSHOST_OK) {
            note(st, o, &reported, "seq %llu %s/%s cmd %u: target returned %ld (recorded result %ld)", r, (long)hr, (long)r->result);
            same = 0;
        } else if (resp->result != r->result) {
            note(st, o, &reported, "seq %llu %s/%s cmd %u: result 0x%lx, recorded 0x%lx", r, (long)resp->result, (long)r->result);
            same = 0;
        } else {
            uint32_t n = resp->data_size > r->resp_size ? resp->data_size : r->resp_size;
            if (resp->data_size != r->resp_size && !has_masks_for(o, r, 'r', 0)) {
                note(st, o, &reported, "seq %llu %s/%s cmd %u: reply %ld bytes, recorded %ld", r, (long)resp->data_size, (long)r->resp_size);
                same = 0;
            } else {
                uint8_t rec[0x200] = { 0 };
                memcpy(rec, r->resp, r->resp_size < sizeof rec ? r->resp_size : sizeof rec);
                long d = first_diff(o, r, 'r', 0, resp->data, rec, n < sizeof rec ? n : sizeof rec);
                if (d >= 0) { note(st, o, &reported, "seq %llu %s/%s cmd %u: reply byte 0x%lx differs (of 0x%lx)", r, d, (long)n); same = 0; }
            }
            for (int i = 0; same && i < r->nbuf; i++) {
                HhrecBuf *b = &r->buf[i];
                if (b->phase != 1 || !outp[i]) continue;
                uint64_t hh = hhrec_fnv(HHREC_FNV_SEED, outp[i], (size_t)b->size);
                if (hh == b->hash) continue;
                if (b->stored == b->size || has_masks_for(o, r, b->kind, b->index)) {
                    long d = first_diff(o, r, b->kind, b->index, outp[i], b->bytes, b->stored);
                    if (d < 0 && b->stored == b->size) continue;   // (only masked bytes differ)
                    note(st, o, &reported, "seq %llu %s/%s cmd %u: out buffer byte 0x%lx differs (size 0x%lx)", r, d, (long)b->size);
                } else {
                    note(st, o, &reported, "seq %llu %s/%s cmd %u: out buffer hash differs (%ld of %ld bytes stored)", r, (long)b->stored, (long)b->size);
                }
                same = 0;
            }
            for (int i = 0; i < r->nobj && i < resp->nobjects; i++)
                if (r->obj_id[i] < MAX_OBJ) map[r->obj_id[i]] = resp->objects[i];
        }
        if (same) st->same++;
        else st->differ++;
        mem->arena_used = mark;
    }
    if (k < 0) { snprintf(st->first_diff, sizeof st->first_diff, "%s", rd.error); rc = -1; }
out:
    free(map), free(resp), free(r);
    hhrec_read_close(&rd);
    return rc;
}
