// tools/rec/replay.h: replay a characterisation recording (hhrec.h) against a target and compare the replies.
// SPDX-License-Identifier: MIT
// The target is sys-host itself (hhreplay golden) or a test double (tests/unit/t_rec.c). Buffers are rebuilt in a
// FakeHost arena; in-buffers get their recorded bytes, out-buffers start zeroed and are compared by hash after the call.
#ifndef SYSHOST_REPLAY_H
#define SYSHOST_REPLAY_H
#include "syshost.h"
#include "../../tests/fake/fake.h"

typedef struct ReplayTarget {
    void *ctx;
    uint32_t (*open)(void *ctx, const char *service);                         // 0 = not implemented
    int (*request)(void *ctx, uint32_t obj, const SyshostReq *req, SyshostResp *resp);   // SYSHOST_OK = handled
    void (*release)(void *ctx, uint32_t obj);                                 // optional
    void (*mem)(void *ctx, uint64_t addr, uint64_t size, const uint8_t *bytes);   // optional: a MEM record (kind 5): map it
} ReplayTarget;

// Bytes to ignore when comparing (values that depend on timing, such as played sample counts): in the records of
// (root, name, cmd), where = 'r' for the reply data or a buffer kind 'b' / 'c' with its index.
typedef struct ReplayMask { char root[64], name[64]; uint32_t cmd; char where; int index; uint32_t off, len; } ReplayMask;

typedef struct ReplayOptions {
    const char *only_root;               // NULL = every root
    const ReplayMask *masks;
    int nmasks;
    int verbose;                         // print every differing record
    long max_report;                     // differing records printed (default 10)
} ReplayOptions;

typedef struct ReplayStats {
    long records, meta, ipc, pcm, shm, mem;
    uint64_t reply_hash;                 // FNV-1a 64 over every reply (result, data, out buffers) the target gave: equal on two builds = same answers
    long compared, same, differ;
    long unimplemented;                  // IPC records whose root service the target does not have
    long skipped;                        // records filtered out, or on an object the target never created
    long truncated;                      // in-buffers recorded only in part (replayed with zeros after the cut)
    char first_diff[256];
} ReplayStats;

// 0 = the file was read to its end (look at st for the verdict); -1 = malformed or unreadable (st->first_diff says why)
int replay_file(const char *path, const ReplayTarget *t, FakeHost *mem, const ReplayOptions *opt, ReplayStats *st);
// "root:name:cmd:where:off:len", where = r | b<index> | c<index>; 0 = ok
int replay_parse_mask(const char *s, ReplayMask *out);
#endif
