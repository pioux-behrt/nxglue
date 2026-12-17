// gfx-host internal: one-shot zstd decoding of whole game files (zstd_dec.h; the shader index reads zstd-compressed
// shader, effect and model archives with it, shader_prep.c). The decoder is the vendored libzstd 1.5.7 decompress
// side (shared/third_party/zstd, BSD-3-Clause, unmodified: the one copy in the tree; sys-host's nup_zstd.c builds it too), built
// into this one unit with the same single-file defines as nup_zstd.c. Every external name the decoder defines is
// renamed to gfxhost__z_* (zstd_names.h, made by tools/zstd_names.sh; the t_core_zstdindex build checks none is left),
// so this copy and sys-host's link into one program side by side. No encoder.
// SPDX-License-Identifier: MIT
#ifndef GFXHOST_ZSTD_NO_RENAME
#include "zstd_names.h"
#endif
#define DEBUGLEVEL 0
#define MEM_MODULE
#undef XXH_NAMESPACE
#define XXH_NAMESPACE gfxhost__z_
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
// (common/zstd_common.c left out: its ZSTD_isError is #undef-ed there, so no rename could reach it; the decoder uses
// the inline ERR_isError, and its one call the decoder needs, ZSTD_getErrorCode, is below)
#include "decompress/huf_decompress.c"
#include "decompress/zstd_ddict.c"
#include "decompress/zstd_decompress.c"
#include "decompress/zstd_decompress_block.c"

#include "zstd_dec.h"

ZSTD_ErrorCode ZSTD_getErrorCode(size_t code) { return ERR_getErrorCode(code); }  // (zstd_common.c's, which is left out)

uint64_t gfxhost__zstd_size(const uint8_t *src, size_t n) {
    if (n < 4 || src[0] != 0x28 || src[1] != 0xB5 || src[2] != 0x2F || src[3] != 0xFD) return 0;
    unsigned long long s = ZSTD_getFrameContentSize(src, n);
    return s == ZSTD_CONTENTSIZE_UNKNOWN || s == ZSTD_CONTENTSIZE_ERROR ? 0 : (uint64_t)s;
}

bool gfxhost__zstd_decode(const uint8_t *src, size_t n, uint8_t *dst, size_t dn) {
    size_t r = ZSTD_decompress(dst, dn, src, n);
    return !ZSTD_isError(r) && r == dn;
}
