// sys-host internal: one zstd decoding stream over a file stored as one zstd frame (NUP codec 1), with
// checkpoints a later stream can resume from (NUP seek index, nup_index.c). The decoder is the vendored libzstd
// 1.5.7 decompress side (shared/third_party/zstd, BSD-3-Clause), compiled into nup_zstd.c only. No encoder.
// A stream keeps the last window of output in its own ring buffer, so short backward reads are served from it.
// Not thread-safe: one thread uses a stream at a time (nup.c hands them out).
// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>

typedef int64_t (*NupzsPread)(void *u, void *dst, uint64_t n, uint64_t off);   // bytes read, -1 error

typedef struct NupZs NupZs;

// A resume point at a block boundary: file position, compressed offset of the next block header (from the
// extent start), history length (the last hist_len bytes of output before pos) and the table flags.
typedef struct NupzsCheckpoint {
    uint64_t pos, coff;
    uint32_t hist_len, flags;
    uint64_t check;   // XXH64 of the entropy record then the history: a damaged record is never loaded
} NupzsCheckpoint;

#define NUPZS_WINDOW_MAX (1u << 27)   // frames with a larger window are refused (128 MiB)
#define NUPZS_E_BACK (-2)             // nupzs_read: the bytes are behind the stream (restart it)

NupZs *nupzs_new(void);
void nupzs_free(NupZs *s);
uint32_t nupzs_entropy_size(void);   // bytes of a checkpoint's entropy record
uint32_t nupzs_format_tag(void);     // decoder version + layout: an index made by another build is not used
// Start file `key` from its first byte: the extent [ext_off, ext_off + ext_size) of `rd` holds one frame of `size`
// bytes (content size in the header). 0 ok, -1 bad or unsupported frame (why says it).
int nupzs_start(NupZs *s, NupzsPread rd, void *u, uint64_t ext_off, uint64_t ext_size, uint64_t size, uint64_t key,
                char *why, size_t why_size);
// Start file `key` at a checkpoint: its entropy record at ent_off and its history at ent_off + entropy size, read
// through ird. 0 ok, -1 error (the stream is then unset).
int nupzs_restore(NupZs *s, NupzsPread rd, void *u, uint64_t ext_off, uint64_t ext_size, uint64_t size, uint64_t key,
                  const NupzsCheckpoint *cp, NupzsPread ird, void *iu, uint64_t ent_off);
// n bytes at off of the current file into dst: from the ring when they are still there, else decoding forward.
// Bytes copied (short only at the end of the file), NUPZS_E_BACK when off is before what the ring holds, -1 error.
int64_t nupzs_read(NupZs *s, void *dst, uint64_t n, uint64_t off);
uint64_t nupzs_key(const NupZs *s);   // the file started (UINT64_MAX: none)
uint64_t nupzs_pos(const NupZs *s);   // bytes decoded so far
uint64_t nupzs_lo(const NupZs *s);    // first file byte the ring still holds
uint64_t nupzs_ring_bytes(const NupZs *s);
uint64_t nupzs_decoded(const NupZs *s);   // bytes this stream decoded since nupzs_new (stats)
// Index writer: decode one more block (bytes produced, 0 at the end of the frame, -1 error); then, at a block
// boundary, take a checkpoint: fills cp, the entropy record (nupzs_entropy_size bytes) and the history as up to
// two segments (a then b, in file order). 0 ok, -1 not at a block boundary.
int64_t nupzs_step(NupZs *s);
int nupzs_checkpoint(const NupZs *s, uint32_t hist_max, NupzsCheckpoint *cp, uint8_t *entropy, const uint8_t **a,
                     size_t *an, const uint8_t **b, size_t *bn);
