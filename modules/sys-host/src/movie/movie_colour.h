// src/movie/movie_colour.h: a movie's YUV colour matrix and range, from the stream (CONTRACTS 4.14 version 3, profile
// value MOVIE_COLOUR). Pure C, no FFmpeg types: movie.c passes FFmpeg's numbers in, which are the ITU-T H.273 code
// points (AVColorSpace = MatrixCoefficients, AVColorRange 1 = limited "tv", 2 = full "pc"). Idea from nxnative
// docs/reference/movies.md "nv12-colorspace" (MIT, the notes only; re-implemented here).
//
// The colour word (SyshostMovieHost.upload_nv12_cs): bits 0-7 the matrix as an H.273 MatrixCoefficients value,
// bit 8 full range. The word is resolved before a host sees it: 0 (and any matrix a host does not know) means BT.601
// limited range, the conversion every host did before version 3. Known matrices: 1 BT.709, 4 FCC, 5 / 6 BT.601,
// 7 SMPTE 240M, 9 / 10 BT.2020 (constant luminance converted as non-constant: no game movie uses it).
// SPDX-License-Identifier: MIT
#ifndef SYSHOST_MOVIE_COLOUR_H
#define SYSHOST_MOVIE_COLOUR_H
#include <stdint.h>

#define MOVIE_COLOUR_FULL 0x100u
#define MOVIE_COLOUR_BT601 6u
#define MOVIE_COLOUR_BT709 1u
#define MOVIE_COLOUR_BT2020 9u

// MOVIE_COLOUR (profile / environment): what the library does with the stream's colour description
enum { MOVIE_COLOUR_STREAM = 0,   // "stream" (default): the stream's matrix and range; undeclared = BT.601 limited
       MOVIE_COLOUR_OFF = 1,      // "bt601": always BT.601 limited (the behaviour before version 3)
       MOVIE_COLOUR_HD = 2 };     // "stream-hd": as stream, but an undeclared matrix is BT.709 at 720 lines and up

static inline int movie_colour_known(uint32_t mc) { return mc == 1 || mc == 4 || mc == 5 || mc == 6 || mc == 7 || mc == 9 || mc == 10; }

// The first declared value of each pair wins (the frame's, then the decoder's, then the container's): pass 0 / 2
// (unspecified) where a source has none. range: 0 unspecified, 1 limited, 2 full.
static inline uint32_t movie_colour_word(int mode, const int spc[3], const int range[3], int height) {
    if (mode == MOVIE_COLOUR_OFF) return 0;
    uint32_t mc = 0;
    int rg = 0;
    for (int i = 0; i < 3 && !mc; i++) if (movie_colour_known((uint32_t)spc[i])) mc = (uint32_t)spc[i];
    for (int i = 0; i < 3 && !rg; i++) if (range[i] == 1 || range[i] == 2) rg = range[i];
    if (!mc) mc = mode == MOVIE_COLOUR_HD && height >= 720 ? MOVIE_COLOUR_BT709 : 0;
    if (mc == 5) mc = MOVIE_COLOUR_BT601;   // (BT.470BG and SMPTE 170M: the same matrix, one word)
    return mc | (rg == 2 ? MOVIE_COLOUR_FULL : 0);
}

// Kr / Kb of a word's matrix (BT.601 for 0 and the unknown)
static inline void movie_colour_k(uint32_t colour, double *kr, double *kb) {
    switch (colour & 0xff) {
    case 1: *kr = 0.2126, *kb = 0.0722; break;
    case 4: *kr = 0.30, *kb = 0.11; break;
    case 7: *kr = 0.212, *kb = 0.087; break;
    case 9: case 10: *kr = 0.2627, *kb = 0.0593; break;
    default: *kr = 0.299, *kb = 0.114; break;
    }
}

// The conversion as three rows of an affine map on (Y, Cb, Cr, 1) sampled as UNORM (0..1): RGB = rows x that.
// Limited range: Y 16..235, Cb / Cr 16..240 (centre 128); full range: Y 0..255, Cb / Cr centre 128 (scale 1).
// gfx-host's nv12.frag computes the same rows from the same word (its own copy: the libraries share no code).
static inline void movie_colour_rows(uint32_t colour, float m[12]) {
    double kr, kb;
    movie_colour_k(colour, &kr, &kb);
    double kg = 1.0 - kr - kb;
    int full = (colour & MOVIE_COLOUR_FULL) != 0;
    double ys = full ? 1.0 : 255.0 / 219.0, yo = full ? 0.0 : -16.0 / 255.0 * ys;
    double cs = full ? 1.0 : 255.0 / 224.0, co = -128.0 / 255.0 * cs;
    double rv = 2.0 * (1.0 - kr), bu = 2.0 * (1.0 - kb);
    double gu = -bu * kb / kg, gv = -rv * kr / kg;
    // R = ys Y + rv Cr', G = ys Y + gu Cb' + gv Cr', B = ys Y + bu Cb' with C' = cs C + co
    const double r[12] = {ys, 0, rv * cs, yo + rv * co,
                          ys, gu * cs, gv * cs, yo + (gu + gv) * co,
                          ys, bu * cs, 0, yo + bu * co};
    for (int i = 0; i < 12; i++) m[i] = (float)r[i];
}

// "BT.709 limited" ... for log lines
static inline const char *movie_colour_name(uint32_t colour) {
    switch (colour & 0xff) {
    case 1: return colour & MOVIE_COLOUR_FULL ? "BT.709 full" : "BT.709 limited";
    case 4: return colour & MOVIE_COLOUR_FULL ? "FCC full" : "FCC limited";
    case 7: return colour & MOVIE_COLOUR_FULL ? "SMPTE 240M full" : "SMPTE 240M limited";
    case 9: case 10: return colour & MOVIE_COLOUR_FULL ? "BT.2020 full" : "BT.2020 limited";
    default: return colour & MOVIE_COLOUR_FULL ? "BT.601 full" : "BT.601 limited";
    }
}

#ifdef SYSHOST_MOVIE_FF_H
// the CPU path's NV12 -> RGBA context flags. swscale's BT.709 limited conversion lands up to 3 levels low on the
// colour clips (the rows: within 2); SWS_ACCURATE_RND does not change that, so the fast path stays
#define MOVIE_COLOUR_SWS_FLAGS SWS_BILINEAR
// (after movie_ff.h) an NV12 -> RGB swscale context set to a colour word: swscale's default is word 0 (BT.601
// limited); RGB out is full range. 0 ok, -1 swscale refused (the context keeps its old conversion).
static inline int movie_colour_sws(struct SwsContext *sws, uint32_t colour) {
    int mc = (colour & 0xff) && movie_colour_known(colour & 0xff) ? (int)(colour & 0xff) : SWS_CS_DEFAULT;
    return sws_setColorspaceDetails(sws, sws_getCoefficients(mc), (colour & MOVIE_COLOUR_FULL) ? 1 : 0,
                                    sws_getCoefficients(SWS_CS_DEFAULT), 1, 0, 1 << 16, 1 << 16) >= 0 ? 0 : -1;
}
#endif
#endif
