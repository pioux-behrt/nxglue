// sys-host: <assert.h> for setup_music.c only (Makefile: -Isrc/setupart/shim on that one file). setup_music.c compiles
// stb_vorbis.c with `#define extern static`, and stb_vorbis.c includes <assert.h> again. glibc's own header guards its
// declarations (_ASSERT_H_DECLS), so the second include declares nothing; zig's bundled glibc assert.h has no such
// guard and redeclares __assert_fail & co. as static (clang: "static declaration follows non-static"). This file
// includes the real header once, so both compilers see the same thing.
// SPDX-License-Identifier: MIT
#pragma once
#include_next <assert.h>
