// gfx-host internal: one-shot zstd decoding (zstd_dec.c). SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The decoded size of the zstd frame at src (its header's content size); 0: not a zstd frame, or no size in it
uint64_t gfxhost__zstd_size(const uint8_t *src, size_t n);
// Decode the frame(s) at src into exactly dn bytes at dst; false: bad data, or another size
bool gfxhost__zstd_decode(const uint8_t *src, size_t n, uint8_t *dst, size_t dn);
