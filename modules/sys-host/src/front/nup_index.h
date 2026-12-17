// sys-host internal: our NUP seek index file (nup_index.c). One small interface so the file's place and format can
// follow the game-data index rules (M3) without touching the reader. The file is ours, made on the player's
// machine from their NUP, bound to that NUP (its size and TOC SHA-256) and to the decoder build (format tag).
// Layout (little-endian): header 96 bytes "NXNUPIX1"; checkpoint data (entropy record + history, each checked by
// its XXH64); file table (file index, count, first checkpoint) sorted by file; checkpoints (pos, coff, hist_len,
// flags, check, data offset); FNV-1a 64 of header + tables at the end.
// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "nup_zstd.h"

typedef struct NupIndex NupIndex;
NupIndex *nupidx_open(const char *path, uint64_t nup_size, const uint8_t toc_sha[32], char *why, size_t why_size);
void nupidx_close(NupIndex *ix);
// the last checkpoint at or before off of file `file`: 1 (cp, data_off set), 0 none
int nupidx_find(const NupIndex *ix, uint32_t file, uint64_t off, NupzsCheckpoint *cp, uint64_t *data_off);
int64_t nupidx_pread(void *ix, void *dst, uint64_t n, uint64_t off);   // NupzsPread over the index file
uint64_t nupidx_checkpoints(const NupIndex *ix);
uint32_t nupidx_interval_mb(const NupIndex *ix);

typedef struct NupIndexW NupIndexW;
NupIndexW *nupidx_w_begin(const char *tmp_path, char *why, size_t why_size);
int nupidx_w_add(NupIndexW *w, uint32_t file, const NupzsCheckpoint *cp, const uint8_t *entropy, const uint8_t *a,
                 size_t an, const uint8_t *b, size_t bn);
// finishes and renames tmp_path to path; 0 ok (bytes = file size). On failure the temporary file is removed.
int nupidx_w_end(NupIndexW *w, const char *path, uint64_t nup_size, const uint8_t toc_sha[32], uint32_t interval_mb,
                 uint64_t *bytes, char *why, size_t why_size);
void nupidx_w_abort(NupIndexW *w);
