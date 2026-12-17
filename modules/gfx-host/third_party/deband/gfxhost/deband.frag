#version 450
//
// Deband: from github.com/crosire/reshade-shaders fd002217 (branch slim) Shaders/Deband.fx, version 3.1:
//   Deband shader by haasn, Copyright (c) 2015 Niklas Haas, MIT (the licence in ../LICENSE);
//   modified and optimized for ReShade by JPulowski.
// gfx-host port (gsr1-dither 12-01, third_party/deband/PROVENANCE), every change marked "gfx-host": ReShadeFX to GLSL
// (tex2Dlod -> textureLod, frac -> fract, mad -> fma-free a * b + c); the UI uniforms fixed at the file's defaults
// (Weber ratio and standard deviation analyses on, depth detection off, threshold 0.007, Weber ratio 0.04, radius 24,
// 1 iteration, no debug view); a still pattern (no frame-to-frame crawl); the texture coordinate from gl_FragCoord, the
// taps kept inside the contents' part of the input (dynamic resolution); its ordered dither left out: the present adds
// the blue-noise dither afterwards (NXGLUE_DITHER, exec_present.c).
// gfx-host (deband-opt 12-04, r4 12-06): one function, deband(), folded into the present (shaders.c splices this text
// after its own #version line: no pass of its own, FSR 1's RCAS stays folded). The random angle and
// distance come from one fetch of the bound 64 x 64 blue noise (binding 1) in place of the permute / mod hash rounds and
// sin / cos; the colour math is mediump (fp16 on Mali); the Weber ratio and the deviation are compared without a division
// or a square root (same thresholds); the one iteration unrolled.

const float db_t1 = 0.007;          // gfx-host: the UI defaults (Threshold, Weber ratio); names prefixed (spliced text)
const float db_t2 = 0.04;
const float db_range = 24.0;          // gfx-host: the file's default radius

// gfx-host: uv the pixel's coordinate in t, px = 1 / size of t, lo / hi the taps' limits (the contents' part), ori the
// pixel's colour for the analyses, base the colour kept where no banding is found (with RCAS folded: ori after
// the sharpen; else ori)
mediump vec3 deband(sampler2D t, sampler2D bn, vec2 uv, vec2 px, vec2 lo, vec2 hi, mediump vec3 ori, mediump vec3 base)
{
    // gfx-host: one blue-noise texel (offset from the dither's own) gives the angle and the distance. The four taps are
    // a quarter turn apart, so the angle only matters in [0, pi/2): the rational parametrisation (1 - s^2, 2s) / (1 + s^2)
    // of 2 atan(s), s in [0, 1), in place of sin / cos; the distance from the same 8-bit value through the golden ratio
    // (an even spread in [0, 1), not monotonic in s).
    float n = texelFetch(bn, (ivec2(gl_FragCoord.xy) + ivec2(29, 13)) & 63, 0).r;
    float s = n * (255.0 / 256.0) + 0.5 / 256.0;
    vec2 o2 = vec2(1.0 - s * s, 2.0 * s) / (1.0 + s * s);
    float dist = fract(n * (255.0 * 0.6180339887) + 0.5) * db_range;
    vec2 pt = dist * px;

    // Sample at quarter-turn intervals around the source pixel
    mediump vec3 r0 = textureLod(t, clamp(uv + pt * o2, lo, hi), 0.0).rgb;                    // SE
    mediump vec3 r1 = textureLod(t, clamp(uv - pt * o2, lo, hi), 0.0).rgb;                    // NW
    mediump vec3 r2 = textureLod(t, clamp(uv + pt * vec2(-o2.y, o2.x), lo, hi), 0.0).rgb;     // NE
    mediump vec3 r3 = textureLod(t, clamp(uv + pt * vec2(o2.y, -o2.x), lo, hi), 0.0).rgb;     // SW

    // Calculate weber ratio. gfx-host: k <= t2 as sum |x - mean| * 0.2 <= t2 * mean (no division; black passes as before)
    mediump vec3 sum4 = r0 + r1 + r2 + r3;
    mediump vec3 mean = (ori + sum4) * 0.2;
    mediump vec3 k = abs(ori - mean) + abs(r0 - mean) + abs(r1 - mean) + abs(r2 - mean) + abs(r3 - mean);

    // Calculate std. deviation. gfx-host: sd <= t1 as sum (16 d)^2 <= 4 (16 t1)^2 (no square root; the 16 keeps the
    // squares of fp16 differences out of the subnormal range)
    mediump vec3 d0 = (r0 - ori) * 16.0, d1 = (r1 - ori) * 16.0, d2 = (r2 - ori) * 16.0, d3 = (r3 - ori) * 16.0;
    mediump vec3 sd2 = d0 * d0 + d1 * d1 + d2 * d2 + d3 * d3;

    // Generate a binary banding map (Weber ratio and standard deviation, one iteration)
    bvec3 weber = lessThanEqual(k * 0.2, db_t2 * mean);
    bvec3 sdev = lessThanEqual(sd2, vec3(4.0 * (16.0 * db_t1) * (16.0 * db_t1)));
    mediump vec3 map = vec3(uvec3(weber) & uvec3(sdev));

    // gfx-host: the ordered dither is left out (the present's blue noise follows)
    return mix(base, sum4 * 0.25, map);
}
