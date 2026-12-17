// The SVC / IPC trace record (CONTRACTS 11): the file the TRACE_SVC=<path> knob writes and tools/trace_replay reads.
// Outside the ABI (a format version of its own). Traces hold game addresses and message bytes: never commit one.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include "nxglue_rt.h"

#define NXRT_TRACE_MAGIC   "NXRTTRC1"
#define NXRT_TRACE_VERSION 2u          // the newest the reader reads (1 and 2); a writer without SDK records writes 1
#define NXRT_TRACE_VERSION_OLDEST 1u
typedef struct NxrtTraceHeader {
    char magic[8];
    uint32_t version, header_size;
    uint64_t title_id;
    uint64_t start_ns;                 // the library clock at the first record
    NxrtLayout layout;                 // the profile's (replay maps the same window)
    uint32_t guest_bits, flags;        // the profile's
} NxrtTraceHeader;

enum { NXRT_TRACE_SVC = 1, NXRT_TRACE_IPC = 2, NXRT_TRACE_SDK = 3 };   // (3: version 2)
typedef struct NxrtTraceRec {          // every record starts so; len = the whole record, 8-aligned
    uint32_t kind, len;
    uint64_t thread;                   // the guest thread id (0: not a guest thread)
    uint64_t t_ns;                     // since start_ns
} NxrtTraceRec;
typedef struct NxrtTraceSvc {
    NxrtTraceRec h;
    uint32_t imm, reserved0;
    uint64_t pc;
    uint64_t in[8], out[8];
} NxrtTraceSvc;
typedef struct NxrtTraceIpc {          // followed by req_len request bytes, then resp_len response bytes (padded to 8)
    NxrtTraceRec h;
    uint32_t handle, result;           // the session handle; the SVC result
    uint32_t req_len, resp_len;
    char name[48];                     // the session's service name
} NxrtTraceIpc;
// Version 2: one call of an SDK row (the recorder, SDKREC=<family>, is wired by step S2). Followed by in_len input
// bytes (what the sig's pointer arguments point to, by the row's size rules), then out_len output bytes (padded to 8).
typedef struct NxrtTraceSdk {
    NxrtTraceRec h;
    uint64_t name_hash;                // nxrt_sdk_hash of the row's mangled name
    char sig[16];                      // the row's sig (NUL-padded)
    uint64_t x[8];                     // argument registers x0-x7
    uint64_t v[8];                     // the low 64 bits of v0-v7
    uint64_t result;                   // x0 (or v0's low bits) after the call
    uint32_t in_len, out_len;
} NxrtTraceSdk;
