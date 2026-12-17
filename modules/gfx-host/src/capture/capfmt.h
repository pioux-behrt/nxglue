// gfx-host frame captures: the file format (docs/CAPTURE.md). Plain C, no Vulkan and no core headers: the capture
// (src/capture/capture.c), the replayer (tools/replay) and the format tests all use this file. Backend-neutral
// (Option C): a capture holds NVN calls, guest memory and images, never a backend object or handle.
//
// A capture is one file: a 16-byte file header, then chunks {u32 tag, u32 codec, u64 length, payload, zero padding
// to 8 bytes}, ending with CAP_END. Integers are little-endian. Content (guest memory, images) is stored once per
// capture as a BLOB keyed by its 128-bit XXH3 hash; MEMW records name blobs by hash.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define CAP_MAGIC "GFXHOSTC"  // 8 bytes ("NVN host capture")
#define CAP_VERSION_MAJOR 1u  // a reader refuses another major version (exit 2 in the replayer)
#define CAP_VERSION_MINOR 0u  // minor: chunks added; readers skip tags they don't know

#define CAP_TAG(a, b, c, d) ((uint32_t)(a) | (uint32_t)(b) << 8 | (uint32_t)(c) << 16 | (uint32_t)(d) << 24)
enum {
    CAP_HEAD = CAP_TAG('H', 'E', 'A', 'D'),  // text: "key\tvalue" lines (game, frames, commit, translator, settings)
    CAP_LAYT = CAP_TAG('L', 'A', 'Y', 'T'),  // text: the layout fingerprint; a replayer with another one refuses
    CAP_NAME = CAP_TAG('N', 'A', 'M', 'E'),  // proc names: u32 count, then count NUL-terminated names (index = CALL.proc)
    CAP_REGN = CAP_TAG('R', 'E', 'G', 'N'),  // a guest region: CapRegion
    CAP_BLOB = CAP_TAG('B', 'L', 'O', 'B'),  // content: u8 hash[16], then the bytes (length = chunk length - 16)
    CAP_MEMW = CAP_TAG('M', 'E', 'M', 'W'),  // guest memory written before the next call: CapMemw
    CAP_CALL = CAP_TAG('C', 'A', 'L', 'L'),  // an NVN call: CapCall, then stack_len bytes of stack arguments
    CAP_RETV = CAP_TAG('R', 'E', 'T', 'V'),  // what a call returned in the live run: CapRetv
    CAP_GCAL = CAP_TAG('G', 'C', 'A', 'L'),  // the library called guest code (command memory callback): CapGcal
    CAP_GRET = CAP_TAG('G', 'R', 'E', 'T'),  // ... and it returned: CapGret
    CAP_FRAM = CAP_TAG('F', 'R', 'A', 'M'),  // a present call ended frame `frame`: CapFram
    CAP_PRES = CAP_TAG('P', 'R', 'E', 'S'),  // the presented image of a frame in the live run: CapPres
    CAP_LPIX = CAP_TAG('L', 'P', 'I', 'X'),  // optional: its RGBA8 pixels, u64 frame, u32 w, u32 h, then w*h*4 bytes
    CAP_MANI = CAP_TAG('M', 'A', 'N', 'I'),  // text: the manifest (also written beside the file as <name>.manifest.tsv)
    CAP_END_ = CAP_TAG('E', 'N', 'D', ' '),
};
enum { CAP_CODEC_RAW = 0 };  // (reserved: compressed payloads in a later minor version)

typedef struct { uint8_t b[16]; } CapHash;

enum { CAP_REGION_ANON = 0x100 };  // CapRegion.kind: pages outside the port's regions (stack, .data), placed on demand
typedef struct {
    uint32_t id, kind, flags, reserved;  // kind / flags: GFXHOST_MEM_* of the port's region
    uint64_t guest_base, reserved_len, committed_len;
} CapRegion;

typedef struct {
    uint64_t addr, len;  // guest address (the replayer places regions at their guest addresses)
    CapHash hash;        // the BLOB holding the bytes
} CapMemw;

enum { CAP_NX = 9, CAP_NV = 8, CAP_STACK_MAX = 64 };
enum { CAP_CALL_NESTED = 1u };  // CapCall.flags: made from guest code the library called (depth > 0)
typedef struct {
    uint64_t seq;          // order of entry, from 0, across threads
    uint32_t proc;         // index into NAME
    uint32_t thread;       // the port's thread id (low 32 bits), for diagnostics
    uint32_t depth;        // 0: the game called it; > 0: inside a GCAL
    uint32_t flags;
    uint32_t stack_len;    // bytes of stack arguments after the struct
    uint32_t reserved;
    uint64_t x[CAP_NX];    // x0..x8
    uint8_t v[CAP_NV][16]; // v0..v7
} CapCall;

typedef struct { uint64_t seq, x0; uint8_t v0[16]; } CapRetv;
typedef struct { uint64_t seq, addr; uint32_t n, reserved; uint64_t args[8]; } CapGcal;
typedef struct { uint64_t seq, x0; } CapGret;
typedef struct { uint64_t frame, seq; } CapFram;

// ---- image digest (digest.c): what a frame's presented image is compared by
enum { CAP_THUMB = 16 };  // block means over a 16 x 16 grid, RGBA8
typedef struct {
    uint32_t w, h;
    CapHash exact;                             // XXH3-128 of w, h and the RGBA8 rows (packed)
    uint64_t dhash;                            // 64-bit difference hash of the luma (9 x 8 grid)
    uint8_t thumb[CAP_THUMB][CAP_THUMB][4];    // per-block mean of each channel
} CapDigest;
typedef struct {
    uint64_t frame;
    uint64_t texture;     // the presented NVNtexture (guest address)
    uint32_t nvn_format;  // its NVN format (0 unknown)
    uint32_t reserved;
    CapDigest d;          // of its RGBA8 readback, as the present shows it (no screen filter, no crop)
} CapPres;

void gfxhost__cap_digest(const uint8_t *rgba, uint32_t w, uint32_t h, CapDigest *out);
// Tolerances for real GPUs (exact = all zero): per-block channel difference, mean over blocks, dhash bits.
typedef struct { int max_block; double max_mean; int max_hamming; } CapTolerance;
typedef struct { bool size_ok, exact; int max_block; double mean; int hamming; } CapCompare;
CapCompare gfxhost__cap_digest_compare(const CapDigest *a, const CapDigest *b);
bool gfxhost__cap_digest_within(const CapCompare *c, const CapTolerance *t);  // t NULL: exact only
// Golden files (text, one line per frame): "frame <n> w=.. h=.. exact=<32 hex> dhash=<16 hex> thumb=<2048 hex>"
void gfxhost__cap_digest_line(FILE *f, uint64_t frame, const CapDigest *d);
bool gfxhost__cap_digest_parse(const char *line, uint64_t *frame, CapDigest *d);

// ---- hashing
CapHash gfxhost__cap_hash128(const void *p, size_t n);
uint64_t gfxhost__cap_hash64(const void *p, size_t n);
void gfxhost__cap_hash_hex(const CapHash *h, char out[33]);

// ---- writer
typedef struct CapWriter CapWriter;
CapWriter *gfxhost__capw_open(const char *path);
bool gfxhost__capw_chunk(CapWriter *w, uint32_t tag, const void *a, size_t na, const void *b, size_t nb);  // payload a then b
// content by hash: written once (true: the blob is in the file now or already was)
bool gfxhost__capw_blob(CapWriter *w, const void *p, size_t n, CapHash *out);
uint64_t gfxhost__capw_bytes(const CapWriter *w);
uint64_t gfxhost__capw_blob_count(const CapWriter *w, uint64_t *dedup_hits);
bool gfxhost__capw_close(CapWriter *w);  // writes END

// ---- reader
typedef struct CapReader CapReader;
typedef struct { uint32_t tag, codec; uint64_t len; uint8_t *data; } CapChunk;  // data: valid until the next call
// errors (bad magic, another major version, truncation) go to err; NULL on failure
CapReader *gfxhost__capr_open(const char *path, char *err, size_t nerr);
int gfxhost__capr_next(CapReader *r, CapChunk *c);  // 1 a chunk, 0 END, -1 error (truncated / corrupt)
uint32_t gfxhost__capr_version_minor(const CapReader *r);
void gfxhost__capr_close(CapReader *r);
// blob index: every BLOB of a capture by hash (the replayer reads the file once, keeps the blobs)
typedef struct CapBlobs CapBlobs;
CapBlobs *gfxhost__capb_new(void);
void gfxhost__capb_put(CapBlobs *b, const CapHash *h, const uint8_t *p, uint64_t n);  // copies
const uint8_t *gfxhost__capb_get(const CapBlobs *b, const CapHash *h, uint64_t *n);
void gfxhost__capb_free(CapBlobs *b);
