// sys-host internal: zstd decoding streams with checkpoints (nup_zstd.h). This file is the only one that sees the
// vendored decoder (shared/third_party/zstd: libzstd 1.5.7, decompress side, BSD-3-Clause, unmodified). It is built as one
// unit like zstd's own single-file decoder (build/single_file_libs/zstddeclib-in.c, same defines), with hidden
// symbols: no ZSTD_ name leaves libsyshost.a for a program's dynamic symbol table.
// Checkpoints need the decoder's state at a block boundary (entropy tables, repeat offsets, the table pointers) and
// the last window of output; restoring puts the history in front of the ring and points the decoder at it, which
// is what the decoder's own continuity rule (ZSTD_checkContinuity) expects of a contiguous prefix.
// SPDX-License-Identifier: MIT
#define DEBUGLEVEL 0
#define MEM_MODULE
#undef XXH_NAMESPACE
#define XXH_NAMESPACE ZSTD_
#undef XXH_PRIVATE_API
#define XXH_PRIVATE_API
#undef XXH_INLINE_ALL
#define XXH_INLINE_ALL
#define ZSTD_LEGACY_SUPPORT 0
#define ZSTD_STRIP_ERROR_STRINGS
#define ZSTD_TRACE 0
#define ZSTD_DISABLE_ASM 1
#define ZSTD_DEPS_NEED_MALLOC
#define ZSTD_STATIC_LINKING_ONLY
#define ZSTDLIB_VISIBLE
#define ZSTDERRORLIB_VISIBLE
#include "common/zstd_deps.h"
#include "common/debug.c"
#include "common/entropy_common.c"
#include "common/error_private.c"
#include "common/fse_decompress.c"
#include "common/zstd_common.c"
#include "decompress/huf_decompress.c"
#include "decompress/zstd_ddict.c"
#include "decompress/zstd_decompress.c"
#include "decompress/zstd_decompress_block.c"

#include "nup_zstd.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define IN_CHUNK (256u << 10)
#define OVER (2u * WILDCOPY_OVERLENGTH)
#define ENTROPY_BYTES ((uint32_t)offsetof(ZSTD_entropyDTables_t, workspace))
// checkpoint flags: which tables are the decoder's own (else the predefined ones), and the two "tables valid" bits
#define CP_LL_OWN 1u
#define CP_ML_OWN 2u
#define CP_OF_OWN 4u
#define CP_LIT 8u
#define CP_FSE 16u

struct NupZs {
    ZSTD_DCtx *d;
    uint8_t *ring;
    size_t rcap;
    size_t out;          // ring offset of the next block; the current segment is ring[0, out)
    size_t old_end;      // after a wrap: the previous segment was ring[0, old_end) ending at file byte wrap_pos
    uint64_t wrap_pos;
    int has_old, started, small;
    uint64_t pos, size, key, decoded;
    size_t bsmax;
    // input
    NupzsPread rd;
    void *u;
    uint64_t ext_off, ext_size, cin;   // cin: compressed bytes consumed (from the extent start)
    uint8_t *in;
    size_t in_cap, in_lo, in_len;      // in[in_lo, in_lo + in_len) = extent bytes [cin, cin + in_len)
};

NupZs *nupzs_new(void) {
    NupZs *s = calloc(1, sizeof *s);
    if (!s) return NULL;
    s->d = ZSTD_createDCtx();
    s->in_cap = IN_CHUNK + ZSTD_BLOCKSIZE_MAX + ZSTD_FRAMEHEADERSIZE_MAX + 64;
    s->in = malloc(s->in_cap);
    if (!s->d || !s->in || ZSTD_isError(ZSTD_DCtx_setParameter(s->d, ZSTD_d_forceIgnoreChecksum, ZSTD_d_ignoreChecksum))) {
        nupzs_free(s);
        return NULL;
    }
    s->key = UINT64_MAX;
    return s;
}
void nupzs_free(NupZs *s) {
    if (!s) return;
    ZSTD_freeDCtx(s->d);
    free(s->ring);
    free(s->in);
    free(s);
}
uint32_t nupzs_entropy_size(void) { return ENTROPY_BYTES; }
uint32_t nupzs_format_tag(void) { return (uint32_t)ZSTD_VERSION_NUMBER << 16 ^ ENTROPY_BYTES; }
uint64_t nupzs_key(const NupZs *s) { return s->started ? s->key : UINT64_MAX; }
uint64_t nupzs_pos(const NupZs *s) { return s->pos; }
uint64_t nupzs_ring_bytes(const NupZs *s) { return s->rcap; }
uint64_t nupzs_decoded(const NupZs *s) { return s->decoded; }
uint64_t nupzs_lo(const NupZs *s) {
    uint64_t lo = s->pos - s->out;
    if (s->has_old && s->out + OVER < s->old_end) lo = s->wrap_pos - (s->old_end - (s->out + OVER));
    return lo;
}

// the input bytes [cin, cin + n) in one piece, reading ahead in IN_CHUNK steps
static const uint8_t *need(NupZs *s, size_t n) {
    if (s->in_len >= n) return s->in + s->in_lo;
    if (s->cin + n > s->ext_size) return NULL;
    if (s->in_lo) { memmove(s->in, s->in + s->in_lo, s->in_len); s->in_lo = 0; }
    uint64_t chunk = s->small ? 64 : IN_CHUNK;   // (a restore reads only the frame header at the start)
    uint64_t want = n - s->in_len < chunk ? chunk : n - s->in_len;
    uint64_t at = s->cin + s->in_len;
    if (want > s->ext_size - at) want = s->ext_size - at;
    if (want > s->in_cap - s->in_len) want = s->in_cap - s->in_len;
    while (s->in_len < n) {
        int64_t r = s->rd(s->u, s->in + s->in_len, want, s->ext_off + at);
        if (r <= 0) return NULL;
        s->in_len += (size_t)r, at += (uint64_t)r, want -= (uint64_t)r;
        if (!want && s->in_len < n) return NULL;
    }
    return s->in;
}
static void consume(NupZs *s, size_t n) { s->in_lo += n, s->in_len -= n, s->cin += n; }

static int ring_fit(NupZs *s, size_t window, uint64_t size) {
    size_t bs = window < ZSTD_BLOCKSIZE_MAX ? window : ZSTD_BLOCKSIZE_MAX;
    uint64_t need_b = (uint64_t)window + 2 * bs + OVER;
    if (size + bs + OVER < need_b) need_b = size + bs + OVER;   // a small file never wraps
    if (need_b > s->rcap) {   // (grows once per larger window, never per read)
        uint8_t *r = realloc(s->ring, (size_t)need_b);
        if (!r) return -1;
        s->ring = r, s->rcap = (size_t)need_b;
    }
    s->bsmax = bs;
    return 0;
}

// frame header up to the first block header
static int begin(NupZs *s, NupzsPread rd, void *u, uint64_t ext_off, uint64_t ext_size, uint64_t size, uint64_t key,
                 int small, char *why, size_t why_size) {
    s->small = small;
    s->started = 0, s->has_old = 0, s->out = 0, s->pos = 0;
    s->rd = rd, s->u = u, s->ext_off = ext_off, s->ext_size = ext_size, s->size = size, s->key = key;
    s->cin = 0, s->in_lo = 0, s->in_len = 0;
    ZSTD_decompressBegin(s->d);
    for (int guard = 0; s->d->stage != ZSTDds_decodeBlockHeader; guard++) {
        size_t n = ZSTD_nextSrcSizeToDecompress(s->d);
        const uint8_t *in = n ? need(s, n) : NULL;
        if (!in || guard > 4) { if (why) snprintf(why, why_size, "short or bad zstd frame header"); return -1; }
        size_t r = ZSTD_decompressContinue(s->d, NULL, 0, in, n);
        if (ZSTD_isError(r)) { if (why) snprintf(why, why_size, "bad zstd frame header"); return -1; }
        consume(s, n);
    }
    const ZSTD_FrameHeader *fp = &s->d->fParams;
    if (fp->frameType != ZSTD_frame || fp->frameContentSize != size || fp->dictID) {
        if (why) snprintf(why, why_size, "zstd frame: content size %llu, want %llu%s", (unsigned long long)fp->frameContentSize,
                          (unsigned long long)size, fp->dictID ? " (needs a dictionary)" : "");
        return -1;
    }
    if (fp->windowSize > NUPZS_WINDOW_MAX) {
        if (why) snprintf(why, why_size, "zstd window %llu MiB over the %u MiB limit", (unsigned long long)(fp->windowSize >> 20),
                          NUPZS_WINDOW_MAX >> 20);
        return -1;
    }
    if (ring_fit(s, (size_t)fp->windowSize, size) != 0) { if (why) snprintf(why, why_size, "out of memory"); return -1; }
    s->small = 0;
    return 0;
}

int nupzs_start(NupZs *s, NupzsPread rd, void *u, uint64_t ext_off, uint64_t ext_size, uint64_t size, uint64_t key,
                char *why, size_t why_size) {
    if (begin(s, rd, u, ext_off, ext_size, size, key, 0, why, why_size) != 0) return -1;
    s->started = 1;
    return 0;
}

int nupzs_restore(NupZs *s, NupzsPread rd, void *u, uint64_t ext_off, uint64_t ext_size, uint64_t size, uint64_t key,
                  const NupzsCheckpoint *cp, NupzsPread ird, void *iu, uint64_t ent_off) {
    if (begin(s, rd, u, ext_off, ext_size, size, key, 1, NULL, 0) != 0) return -1;
    ZSTD_DCtx *d = s->d;
    if (cp->pos > size || cp->coff >= ext_size || cp->hist_len > cp->pos || cp->hist_len > d->fParams.windowSize ||
        cp->hist_len + s->bsmax + OVER > s->rcap)
        return -1;
    if (ird(iu, &d->entropy, ENTROPY_BYTES, ent_off) != (int64_t)ENTROPY_BYTES) return -1;
    if (cp->hist_len && ird(iu, s->ring, cp->hist_len, ent_off + ENTROPY_BYTES) != (int64_t)cp->hist_len) return -1;
    XXH64_state_t x;
    XXH64_reset(&x, 0);
    XXH64_update(&x, &d->entropy, ENTROPY_BYTES);
    XXH64_update(&x, s->ring, cp->hist_len);
    if (XXH64_digest(&x) != cp->check) { s->key = UINT64_MAX; return -1; }   // damaged: never decode with it
    d->LLTptr = cp->flags & CP_LL_OWN ? d->entropy.LLTable : LL_defaultDTable;
    d->MLTptr = cp->flags & CP_ML_OWN ? d->entropy.MLTable : ML_defaultDTable;
    d->OFTptr = cp->flags & CP_OF_OWN ? d->entropy.OFTable : OF_defaultDTable;
    d->HUFptr = d->entropy.hufTable;
    d->litEntropy = !!(cp->flags & CP_LIT);
    d->fseEntropy = !!(cp->flags & CP_FSE);
    d->decodedSize = cp->pos;
    d->processedCSize = cp->coff;
    d->prefixStart = s->ring;
    d->virtualStart = s->ring;
    d->dictEnd = s->ring;
    d->previousDstEnd = s->ring + cp->hist_len;
    s->out = cp->hist_len;
    s->pos = cp->pos;
    s->cin = cp->coff, s->in_lo = 0, s->in_len = 0;
    s->started = 1;
    return 0;
}

int64_t nupzs_step(NupZs *s) {
    ZSTD_DCtx *d = s->d;
    if (!s->started) return -1;
    for (;;) {
        size_t n = ZSTD_nextSrcSizeToDecompress(d);
        if (!n) return 0;   // end of the frame
        const uint8_t *in = need(s, n);
        if (!in) return -1;
        ZSTD_nextInputType_e t = ZSTD_nextInputType(d);
        if (t == ZSTDnit_block || t == ZSTDnit_lastBlock) {
            if (s->out + s->bsmax + OVER > s->rcap) {   // wrap: the segment before stays readable (extDict)
                s->old_end = s->out, s->wrap_pos = s->pos, s->has_old = 1, s->out = 0;
            }
            size_t r = ZSTD_decompressContinue(d, s->ring + s->out, s->rcap - s->out, in, n);
            if (ZSTD_isError(r) || s->pos + r > s->size) return -1;
            consume(s, n);
            s->out += r, s->pos += r, s->decoded += r;
            if (r) return (int64_t)r;
            continue;
        }
        size_t r = ZSTD_decompressContinue(d, NULL, 0, in, n);
        if (ZSTD_isError(r)) return -1;
        consume(s, n);
    }
}

int64_t nupzs_read(NupZs *s, void *dst_, uint64_t n, uint64_t off) {
    uint8_t *dst = dst_;
    if (!s->started) return -1;
    if (off >= s->size) return 0;
    if (n > s->size - off) n = s->size - off;
    uint64_t done = 0;
    while (done < n) {
        uint64_t at = off + done, cur_lo = s->pos - s->out;
        if (at >= cur_lo && at < s->pos) {
            uint64_t k = s->pos - at < n - done ? s->pos - at : n - done;
            memcpy(dst + done, s->ring + (at - cur_lo), (size_t)k);
            done += k;
            continue;
        }
        if (s->has_old && at < s->wrap_pos && at >= nupzs_lo(s)) {
            uint64_t base = s->wrap_pos - s->old_end;   // file byte at ring[0] of the old segment
            uint64_t k = s->wrap_pos - at < n - done ? s->wrap_pos - at : n - done;
            memcpy(dst + done, s->ring + (at - base), (size_t)k);
            done += k;
            continue;
        }
        if (at < s->pos) return done ? (int64_t)done : NUPZS_E_BACK;
        int64_t r = nupzs_step(s);
        if (r < 0) return -1;
        if (r == 0) break;
    }
    return (int64_t)done;
}

int nupzs_checkpoint(const NupZs *s, uint32_t hist_max, NupzsCheckpoint *cp, uint8_t *entropy, const uint8_t **a,
                     size_t *an, const uint8_t **b, size_t *bn) {
    const ZSTD_DCtx *d = s->d;
    if (!s->started || d->stage != ZSTDds_decodeBlockHeader || d->ddict) return -1;
    uint64_t h = d->fParams.windowSize < hist_max ? d->fParams.windowSize : hist_max;
    if (h > s->pos) h = s->pos;
    uint32_t fl = 0;
    if (d->LLTptr == d->entropy.LLTable) fl |= CP_LL_OWN; else if (d->LLTptr != LL_defaultDTable) return -1;
    if (d->MLTptr == d->entropy.MLTable) fl |= CP_ML_OWN; else if (d->MLTptr != ML_defaultDTable) return -1;
    if (d->OFTptr == d->entropy.OFTable) fl |= CP_OF_OWN; else if (d->OFTptr != OF_defaultDTable) return -1;
    if (d->HUFptr != d->entropy.hufTable) return -1;
    if (d->litEntropy) fl |= CP_LIT;
    if (d->fseEntropy) fl |= CP_FSE;
    memcpy(entropy, &d->entropy, ENTROPY_BYTES);
    // history: the tail of the old segment, then the current one
    size_t cur = s->out < h ? s->out : (size_t)h;
    size_t from_old = (size_t)h - cur;
    if (from_old && (!s->has_old || from_old + s->out + OVER > s->old_end)) return -1;
    *a = from_old ? s->ring + s->old_end - from_old : NULL;
    *an = from_old;
    *b = s->ring + s->out - cur;
    *bn = cur;
    cp->pos = s->pos, cp->coff = s->cin, cp->hist_len = (uint32_t)h, cp->flags = fl;
    XXH64_state_t x;
    XXH64_reset(&x, 0);
    XXH64_update(&x, entropy, ENTROPY_BYTES);
    if (*an) XXH64_update(&x, *a, *an);
    XXH64_update(&x, *b, *bn);
    cp->check = XXH64_digest(&x);
    return 0;
}
