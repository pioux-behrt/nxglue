// src/sdk/image_jpeg.c: the image.jpeg rows (family image.jpegdec, tier L2): nn::image::JpegDecoder::Decode of the
// SDKs whose decoder takes the caller's work buffer (layout variant "jd1"), on the vendored IJG libjpeg 8c
// (third_party/libjpeg: the version the SDK names, built with the SDK's one-byte boolean). Analyze, the setters and
// the getters stay lifted: they share the JpegDecoder object with this row (guest bytes, read here at the call).
// Behaviour observed on the user's own executable (black-box, design 3.2), pinned by t_sdk_image:
//   JpegDecoder  +8 i32 state (0 new, 1 data set, 2 analyzed), +0x10 data, +0x18 size, +0x20 i32 resolution
//                denominator, +0x24 i32 pixel format (0 RGBA8, 1 RGB8), +0x28 analyzed width, +0x2C height
//   Decode(out, out_size, alignment, work, work_size): aborts unless analyzed, format 0/1, and work_size > 24 * width
//     (RGBA: an 8-row RGB strip at the end of the work buffer) or > 0 (RGB). libjpeg runs on a bump pool over the
//     rest of the work buffer (free is a no-op), no getenv, RGB out, scale 1/denominator, JDCT_ISLOW, no fancy
//     upsampling, no block smoothing; the result must be width x height x 3 components, else status -32. Rows go to
//     out at a pitch of width rounded up to alignment pixels (AArch64 sdiv: alignment 0 gives pitch 0), 8 rows a
//     call; RGBA writes alpha 0xFF. out_size is not checked. A libjpeg error longjmps out: the rows already written
//     stay; the status comes from the message code (status_of below). Pixels are libjpeg's, so they are bit-exact
//     with the SDK's when the build matches (proved on the user's own data with the guest decoder run natively).
// The work buffer is not written here: the guest leaves only libjpeg's private state there (opaque to the game).
// SPDX-License-Identifier: MIT
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sdk_internal.h"
#include "image_jpeg.h"
#include "jpeglib.h"
#include "jerror.h"

// The SDK's map from a libjpeg message code (and its first parameter) to the decoder status.
static int32_t status_of(int code, int parm) {
    uint32_t k = (uint32_t)code - 24u;
    if (k > 48u) return -32;
    if ((0x0001404003258014ull >> k) & 1u) return -33;
    if ((0x00001e0008000001ull >> k) & 1u) return -64;
    if (k == 32u) return parm == 250 ? -65 : -64;
    return -32;
}

typedef struct {
    struct jpeg_error_mgr pub;
    jmp_buf jb;
    int32_t status, armed;
} ShJErr;

static void sh_error_exit(j_common_ptr c) {
    ShJErr *e = (ShJErr *)c->err;
    e->status = status_of(e->pub.msg_code, e->pub.msg_parm.i[0]);
    longjmp(e->jb, 1);
}
static void sh_output_message(j_common_ptr c) { (void)c; }

// AArch64 sdiv / msub: the remainder of a / b (b == 0 gives a; INT32_MIN / -1 gives 0)
static int32_t a64_rem(int32_t a, int32_t b) {
    if (b == 0) return a;
    if (b == -1) return 0;
    return a % b;
}
static int32_t pitch_px(int32_t w, int32_t align) {
    int32_t r = a64_rem(w, align);
    return r == 0 ? w : (int32_t)((uint32_t)w + (uint32_t)align - (uint32_t)r);
}

int32_t sh_jpeg_decode(const ShJpegCall *k, ShJpegOut *o) {
    // (the caller checked the abort cases and mapped out and data)
    ShJPool pool;
    memset(&pool, 0, sizeof pool);
    pool.size = k->pool_size;
    struct jpeg_decompress_struct ci;
    ShJErr err;
    memset(&ci, 0, sizeof ci);
    memset(&err, 0, sizeof err);
    ci.client_data = &pool;
    jpeg_std_error(&err.pub);
    err.pub.error_exit = sh_error_exit;
    err.pub.output_message = sh_output_message;
    ci.err = &err.pub;
    uint8_t *strip = NULL;
    int32_t w = k->w, h = k->h, st;
    if (setjmp(err.jb)) {
        if (!err.armed) {   // (an error inside jpeg_create_decompress: the SDK's longjmp target is not set yet)
            o->fatal = 1;
            sh_jpool_free(&pool);
            return 0;
        }
        st = err.status;
        goto done;
    }
    jpeg_create_decompress(&ci);
    err.armed = 1;
    jpeg_mem_src(&ci, (unsigned char *)(uintptr_t)k->data, (unsigned long)k->data_size);
    if (jpeg_read_header(&ci, FALSE) != JPEG_HEADER_OK) {
        err.pub.msg_code = 25;
        err.pub.error_exit((j_common_ptr)&ci);
    }
    ci.out_color_space = JCS_RGB;
    ci.scale_num = 1;
    ci.scale_denom = (unsigned)k->denom;
    ci.dct_method = JDCT_ISLOW;
    ci.do_fancy_upsampling = FALSE;
    ci.do_block_smoothing = FALSE;
    jpeg_start_decompress(&ci);
    if ((int32_t)ci.output_width != w || (int32_t)ci.output_height != h || ci.output_components != 3) {
        err.pub.msg_code = 25;
        err.pub.error_exit((j_common_ptr)&ci);
    }
    if (!o->out) { o->fatal = 1; st = 0; goto done; }   // (the SDK would fault on its first row)
    if (k->fmt == 0) {
        int64_t pitch4 = (int64_t)pitch_px(w, k->align) * 4;
        strip = malloc((size_t)w * 24u);
        if (!strip) { o->fatal = 1; st = 0; goto done; }
        JSAMPROW rows[8];
        for (int i = 0; i < 8; i++) rows[i] = strip + (size_t)i * 3u * (size_t)w;
        while ((int32_t)ci.output_scanline < h) {
            int32_t s0 = (int32_t)ci.output_scanline, left = h - s0;
            JDIMENSION n = jpeg_read_scanlines(&ci, rows, (JDIMENSION)(left < 8 ? left : 8));
            for (JDIMENSION i = 0; (int32_t)i < (int32_t)n; i++) {
                uint8_t *d = o->out + ((int64_t)s0 + (int64_t)i) * pitch4 - o->lo;
                const uint8_t *s = rows[i];
                for (int32_t x = 0; x < w; x++, s += 3, d += 4) d[0] = s[0], d[1] = s[1], d[2] = s[2], d[3] = 0xFF;
            }
        }
    } else {
        int64_t pitch3 = (int32_t)((uint32_t)pitch_px(w, k->align) * 3u);
        while ((int32_t)ci.output_scanline < h) {
            int32_t s0 = (int32_t)ci.output_scanline, left = h - s0, n = left < 8 ? left : 8;
            JSAMPROW rows[8];
            for (int32_t i = 0; i < n; i++) rows[i] = o->out + ((int64_t)s0 + i) * pitch3 - o->lo;
            jpeg_read_scanlines(&ci, rows, (JDIMENSION)n);
        }
    }
    st = jpeg_finish_decompress(&ci) ? 0 : -32;
done:
    jpeg_destroy_decompress(&ci);
    free(strip);
    if (pool.oom) o->fatal = 1;   // (host heap exhausted: the pool's answers no longer match the SDK's)
    sh_jpool_free(&pool);
    return st;
}

// The span of out the decode can write: rows 0 .. h-1 at the pitch, each width x bytes-per-pixel (the pitch may be
// 0 or negative for odd alignments; the span covers every row).
static int span(int32_t w, int32_t h, int32_t align, int32_t fmt, int64_t *lo, int64_t *hi) {
    int64_t p = fmt == 0 ? (int64_t)pitch_px(w, align) * 4 : (int64_t)(int32_t)((uint32_t)pitch_px(w, align) * 3u);
    int64_t last = (int64_t)(h - 1) * p, row = (int64_t)w * (fmt == 0 ? 4 : 3);
    *lo = last < 0 ? last : 0;
    *hi = (last > 0 ? last : 0) + row;
    return *hi > *lo;
}

// nn::image::JpegDecoder::Decode(void *out, size_t out_size, int alignment, void *work, size_t work_size) -> status
static int32_t jrow_decode(const NxSdkEnv *e, uint64_t self, uint64_t out, uint64_t out_size, int32_t align,
                           uint64_t work, uint64_t work_size) {
    (void)out_size;
    const uint8_t *obj = sdk_g2h(e, self, 0x30, 0);
    if (!obj) syshost__sdk_fatal(e, "nn::image row: JpegDecoder not mapped");
    int32_t state, denom, fmt, w, h;
    uint64_t data, size;
    memcpy(&state, obj + 8, 4), memcpy(&data, obj + 0x10, 8), memcpy(&size, obj + 0x18, 8);
    memcpy(&denom, obj + 0x20, 4), memcpy(&fmt, obj + 0x24, 4), memcpy(&w, obj + 0x28, 4), memcpy(&h, obj + 0x2C, 4);
    if (state <= 1) syshost__sdk_fatal(e, "nn::image::JpegDecoder::Decode before Analyze (SDK abort)");
    if (fmt != 0 && fmt != 1) syshost__sdk_fatal(e, "nn::image::JpegDecoder::Decode: pixel format (SDK abort)");
    // (24 * width as the SDK computes it: sbfiz #3, #29 of the 32-bit 3 * width)
    uint64_t strip = fmt == 0 ? (uint64_t)((int64_t)((int32_t)((uint32_t)w * 3u << 3) >> 3) * 8) : 0;
    if (strip >= work_size) syshost__sdk_fatal(e, "nn::image::JpegDecoder::Decode: work buffer too small (SDK abort)");
    (void)work;
    ShJpegCall k = { .w = w, .h = h, .align = align, .denom = denom, .fmt = fmt, .data_size = size,
                     .pool_size = work_size - strip };
    if (size) {
        k.data = sdk_g2h(e, data, size, 0);
        if (!k.data && data) syshost__sdk_fatal(e, "nn::image row: JPEG data not mapped");
    }
    ShJpegOut o = { 0 };
    int64_t lo = 0, hi = 0;
    if (span(w, h, align, fmt, &lo, &hi)) o.out = sdk_g2h(e, out + (uint64_t)lo, (uint64_t)(hi - lo), 1);
    o.lo = lo;
    int32_t st = sh_jpeg_decode(&k, &o);
    if (o.fatal) syshost__sdk_fatal(e, "nn::image row: output not mapped, or the host decoder failed");
    if (o.out) sdk_os_write(e, out + (uint64_t)lo, (uint64_t)(hi - lo));
    return st;
}

#define JD1 "jd1:" SH_JD1_BUILDS
static const NxSdkRow g_rows[] = {
    { "image.jpegdec", NX_SDK_L2, 0u, "_ZN2nn5image11JpegDecoder6DecodeEPvmiS2_m", "tplipl>i", (NxSdkFn)jrow_decode, JD1 },
};
const NxSdkRow *syshost__sdk_image_rows(uint32_t *count) {
    *count = sizeof g_rows / sizeof g_rows[0];
    return g_rows;
}
