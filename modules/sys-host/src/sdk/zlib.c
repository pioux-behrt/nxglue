// src/sdk/zlib.c: zlib rows, tier L0 (functions of their arguments and the bytes they point at; no state kept
// between calls). Two families:
//   zlib.inflate  nn::util's one-shot decompressors (Zlib / Gzip / raw Deflate) and GetGzipDecompressedSize
//   zlib.check    the zlib checksums crc32 / crc32_z / adler32 / adler32_z (the SDK exports them as nnutilZlib_*)
// The host side is zlib 1.3.1 (third_party/zlib, zlib licence, built with Z_PREFIX), inflate side only. Inflate's
// output is fixed by the stream, so the host version need not be the guest's; where versions could differ (how
// far a broken stream is written before the error) the mode-F harness (tools/sdkbind SDKDIFF) is the judge.
// Not here, and why (they stay lifted):
//   - compression (nn::util::Compress*, deflate*): deflate's bytes depend on the zlib version and options, and a
//     game may hash or compare compressed data; a row needs a native build of the guest's exact version.
//   - zlib's own stream API (nnutilZlib_inflate*, the nn::util Streaming* contexts): the z_stream and its state live
//     in guest memory, the allocator is a guest callback (a row cannot call lifted code), and a stream begun on one
//     side cannot continue on the other.
//   - crc32_combine / adler32_combine: zlib 1.3 changed the result for len2 <= 0; get_crc_table returns a guest
//     table address.
// The behaviour of each row was observed on the user's own executable (the retail one-shot helper: a z_stream on
// the stack, inflateInit2_ with the work buffer as a bump allocator, inflate(Z_FINISH), inflateEnd) and is pinned
// by t_sdk_zlib. SPDX-License-Identifier: MIT
#include <stdlib.h>
#include <string.h>
#include "sdk_internal.h"
#include "zlib.h"   // third_party/zlib (Z_PREFIX: z_inflate ...)

// The guest's work allocator: a bump pointer over [work, work + size), no alignment, nothing freed. The one-shot
// helper's inflateInit2_ takes the inflate state (0x1BF8 bytes in zlib 1.2.11 / 1.2.12; 1.2.8 takes 0x1BF0) and fails
// (the call returns false) when the bump end passes the buffer end; both sums wrap at 64 bits, as in the guest. The
// window (taken only when inflate stops short of the end) changes the result code but not the result: the stream
// ended short either way.
#define GUEST_INFLATE_STATE 0x1BF8u

typedef struct { uint8_t *p, *end; } Bump;
static voidpf bump_alloc(voidpf o, uInt items, uInt size) {
    Bump *b = o;
    size_t n = (size_t)items * size;
    if ((size_t)(b->end - b->p) < n) return Z_NULL;
    void *r = b->p;
    b->p += (n + 15) & ~(size_t)15;
    if (b->p > b->end) b->p = b->end;
    return r;
}
static void bump_free(voidpf o, voidpf a) { (void)o, (void)a; }

// The host side's own memory (inflate state + a 32 KiB window): per thread, reused.
#define HOST_WORK (64u * 1024u)
static _Thread_local uint8_t *t_work;

static int32_t zrow_oneshot(const NxSdkEnv *env, uint64_t dst, uint64_t dst_size, uint64_t src, uint64_t src_size,
                         uint64_t work, uint64_t work_size, int wbits) {
    if (work + GUEST_INFLATE_STATE > work + work_size) return 0;   // (the guest's inflateInit2_: Z_MEM_ERROR)
    uint32_t in_n = (uint32_t)src_size, out_n = (uint32_t)dst_size;   // (avail_in / avail_out are uInt)
    const uint8_t *in = in_n ? sdk_g2h(env, src, in_n, 0) : (src ? sdk_g2h(env, src, 1, 0) : NULL);
    uint8_t *out = out_n ? sdk_g2h(env, dst, out_n, 1) : (dst ? sdk_g2h(env, dst, 1, 0) : NULL);
    if (in_n && !in) return 0;      // (not mapped: the lifted code would fault)
    if (!out) return 0;             // (next_out NULL: inflate's Z_STREAM_ERROR)
    if (!t_work && !(t_work = malloc(HOST_WORK))) return 0;
    Bump b = { t_work, t_work + HOST_WORK };
    z_stream s;
    memset(&s, 0, sizeof s);
    s.next_in = (Bytef *)(uintptr_t)in;
    s.avail_in = in_n;
    s.next_out = out;
    s.avail_out = out_n;
    s.zalloc = bump_alloc, s.zfree = bump_free, s.opaque = &b;
    if (inflateInit2(&s, wbits) != Z_OK) return 0;
    int r = inflate(&s, Z_FINISH);
    uint32_t wrote = out_n - s.avail_out;
    inflateEnd(&s);
    if (wrote) sdk_os_write(env, dst, wrote);
    return r == Z_STREAM_END;
}

// nn::util::DecompressZlib / DecompressGzip / DecompressDeflate(void *dst, size_t dst_size, void const *src,
// size_t src_size, void *work, size_t work_size) -> bool: windowBits 15 / 31 / -15. True only when the stream ended
// (Z_STREAM_END); input after the end and output room left over are not checked. On false, dst holds whatever
// inflate wrote before it stopped.
static int32_t zrow_decompress_zlib(const NxSdkEnv *e, uint64_t d, uint64_t dn, uint64_t s, uint64_t sn, uint64_t w, uint64_t wn) {
    return zrow_oneshot(e, d, dn, s, sn, w, wn, 15);
}
static int32_t zrow_decompress_gzip(const NxSdkEnv *e, uint64_t d, uint64_t dn, uint64_t s, uint64_t sn, uint64_t w, uint64_t wn) {
    return zrow_oneshot(e, d, dn, s, sn, w, wn, 31);
}
static int32_t zrow_decompress_deflate(const NxSdkEnv *e, uint64_t d, uint64_t dn, uint64_t s, uint64_t sn, uint64_t w, uint64_t wn) {
    return zrow_oneshot(e, d, dn, s, sn, w, wn, -15);
}

// nn::util::GetGzipDecompressedSize(void const *src, size_t size): the 32-bit ISIZE trailer at src + size - 4,
// unchecked (size < 4 reads before src, as the guest does).
static uint64_t zrow_gzip_size(const NxSdkEnv *e, uint64_t src, uint64_t size) {
    const uint8_t *p = sdk_g2h(e, src + size - 4, 4, 0);
    if (!p) return 0;
    uint32_t v;
    memcpy(&v, p, 4);
    return v;
}

// crc32 / adler32 (zlib): NULL buf gives the start value (crc 0, adler 1) whatever the length; the result is 32 bits
// in a 64-bit register. The input value's upper 32 bits are ignored.
static uint64_t zrow_crc(const NxSdkEnv *e, uint64_t crc, uint64_t buf, uint64_t len) {
    if (!buf) return 0;
    const uint8_t *p = len ? sdk_g2h(e, buf, len, 0) : NULL;
    if (len && !p) return 0;
    return crc32_z(crc & 0xFFFFFFFFu, p ? p : (const Bytef *)"", (z_size_t)len);
}
static uint64_t zrow_adler(const NxSdkEnv *e, uint64_t adler, uint64_t buf, uint64_t len) {
    if (!buf) return 1;
    const uint8_t *p = len ? sdk_g2h(e, buf, len, 0) : NULL;
    if (len && !p) return 1;
    return adler32_z(adler & 0xFFFFFFFFu, p ? p : (const Bytef *)"", (z_size_t)len);
}
static uint64_t zrow_crc32(const NxSdkEnv *e, uint64_t crc, uint64_t buf, int32_t len) { return zrow_crc(e, crc, buf, (uint32_t)len); }
static uint64_t zrow_crc32_z(const NxSdkEnv *e, uint64_t crc, uint64_t buf, uint64_t len) { return zrow_crc(e, crc, buf, len); }
static uint64_t zrow_adler32(const NxSdkEnv *e, uint64_t a, uint64_t buf, int32_t len) { return zrow_adler(e, a, buf, (uint32_t)len); }
static uint64_t zrow_adler32_z(const NxSdkEnv *e, uint64_t a, uint64_t buf, uint64_t len) { return zrow_adler(e, a, buf, len); }

static const NxSdkRow g_rows[] = {
    NX_SDK_ROW("zlib.inflate", NX_SDK_L0, "_ZN2nn4util14DecompressZlibEPvmPKvmS1_m", "plplpl>i", zrow_decompress_zlib),
    NX_SDK_ROW("zlib.inflate", NX_SDK_L0, "_ZN2nn4util14DecompressGzipEPvmPKvmS1_m", "plplpl>i", zrow_decompress_gzip),
    NX_SDK_ROW("zlib.inflate", NX_SDK_L0, "_ZN2nn4util17DecompressDeflateEPvmPKvmS1_m", "plplpl>i", zrow_decompress_deflate),
    NX_SDK_ROW("zlib.inflate", NX_SDK_L0, "_ZN2nn4util23GetGzipDecompressedSizeEPKvm", "pl>l", zrow_gzip_size),
    NX_SDK_ROW("zlib.check", NX_SDK_L0, "nnutilZlib_crc32", "lpi>l", zrow_crc32),
    NX_SDK_ROW("zlib.check", NX_SDK_L0, "nnutilZlib_crc32_z", "lpl>l", zrow_crc32_z),
    NX_SDK_ROW("zlib.check", NX_SDK_L0, "nnutilZlib_adler32", "lpi>l", zrow_adler32),
    NX_SDK_ROW("zlib.check", NX_SDK_L0, "nnutilZlib_adler32_z", "lpl>l", zrow_adler32_z),
};
const NxSdkRow *syshost__sdk_zlib_rows(uint32_t *count) {
    *count = sizeof g_rows / sizeof g_rows[0];
    return g_rows;
}
