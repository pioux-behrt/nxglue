// src/sdk/image_jpeg.h: the host side of the image.jpeg rows (image_jpeg.c) and its libjpeg memory backend
// (image_jmem.c), shared with tests/unit/t_sdk_image.c. SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>

// Layout variant jd1: the sdk builds (module ids) whose JpegDecoder was checked against the row (owner 11-19 Q8:
// verified build-id lists are committed). A build is listed after its decoder matched on the user's own data.
// 11-20 (unlift-jpeg): the guest decoder and the row gave the same status and bytes on 11,660-33,040 cases each
#define SH_JD1_BUILDS \
    "3ae34e689d7a35f13cbf42bfd672af8b5eb64a9d," \
    "ae34e75d02925f4417b24499ad80c39412fc76db," \
    "ba520906609c503227871a314a94fb5f6ccbe444," \
    "e29be8ad6778527aa248310d0c71a8a51c4643a3," \
    "fcf93a41b08c5193a1410d262602dc621617c56f"

// libjpeg's memory: the SDK's bump pool over the work buffer, emulated: `size` bytes, a request fails (NULL) when it
// does not fit in what is left; free is a no-op; the pool restarts at jpeg_mem_init / jpeg_mem_term. The bytes come
// from the host heap (blk), freed together at the end.
typedef struct ShJPool {
    uint64_t size, used;
    void **blk;
    size_t nblk, cap;
    int oom;   // (host malloc failed)
} ShJPool;
void sh_jpool_free(ShJPool *p);

typedef struct ShJpegCall {
    int32_t w, h, align, denom, fmt;   // fmt 0 RGBA8, 1 RGB8
    const uint8_t *data;               // host pointer (NULL when the guest's is NULL or the size is 0)
    uint64_t data_size, pool_size;
} ShJpegCall;
typedef struct ShJpegOut {
    uint8_t *out;   // host pointer of guest out + lo (NULL: not mapped)
    int64_t lo;     // the span's start relative to out (<= 0)
    int fatal;      // the SDK would abort or fault here
} ShJpegOut;
// The SDK's decode (status: 0 ok, -32 / -33 / -64 / -65 as the SDK maps libjpeg's messages).
int32_t sh_jpeg_decode(const ShJpegCall *k, ShJpegOut *o);
