// src/img/img_codec.c: the game identity's image codec (src/front/img_codec.h). stb_image v2.34 (JPEG only) and
// stb_image_write v1.18 (PNG), third_party/stb, public domain or MIT, unmodified; compiled here with internal linkage
// (no stbi_ symbol leaves libsyshost.a) and warnings off for this file only (Makefile). SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../front/img_codec.h"

#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_NO_FAILURE_STRINGS
#define STBI_MAX_DIMENSIONS 4096
#include "../../third_party/stb/stb_image.h"

#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#include "../../third_party/stb/stb_image_write.h"

unsigned char *syshost__jpeg_decode(const unsigned char *buf, size_t n, int *w, int *h) {
    if (!buf || n < 4 || n > (size_t)64 << 20 || !w || !h) return NULL;
    if (buf[0] != 0xFF || buf[1] != 0xD8) return NULL;   // (SOI: a JPEG only)
    int comp = 0;
    unsigned char *p = stbi_load_from_memory(buf, (int)n, w, h, &comp, 4);
    if (p && (*w <= 0 || *h <= 0)) { stbi_image_free(p); return NULL; }
    return p;
}

typedef struct { FILE *f; int ok; } PngOut;
static void png_out(void *ctx, void *data, int size) {
    PngOut *o = ctx;
    if (o->ok && fwrite(data, 1, (size_t)size, o->f) != (size_t)size) o->ok = 0;
}
int syshost__png_write(const char *path, const unsigned char *rgba, int w, int h) {
    if (!path || !rgba || w <= 0 || h <= 0) return 0;
    PngOut o = {fopen(path, "wb"), 1};
    if (!o.f) return 0;
    int r = stbi_write_png_to_func(png_out, &o, w, h, 4, rgba, w * 4);
    if (fclose(o.f) != 0) o.ok = 0;
    return r && o.ok;
}
