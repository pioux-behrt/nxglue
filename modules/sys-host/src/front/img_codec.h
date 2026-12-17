// src/front/img_codec.h: the image codec of the game identity (src/img/img_codec.c: stb_image, JPEG only, and
// stb_image_write, PNG; both with internal linkage inside that object). SPDX-License-Identifier: MIT
#ifndef SYSHOST_IMG_CODEC_H
#define SYSHOST_IMG_CODEC_H
#include <stddef.h>
// RGBA, w x h (free() it); NULL: not a JPEG, or larger than 4096 x 4096
unsigned char *syshost__jpeg_decode(const unsigned char *buf, size_t n, int *w, int *h);
// 1 = written (a new file at path); 0 = failed
int syshost__png_write(const char *path, const unsigned char *rgba, int w, int h);
#endif
