// gfx-host: generic screen-space ambient occlusion (exec_ao.c), a fragment-shader port of Intel XeGTAO's main pass
// (third_party/xegtao: MIT, Copyright (C) 2016-2021 Intel Corporation; PROVENANCE). The caller prepends
// "#version 450" and "#define AO_PASS <n>". Every pass reads its inputs with texelFetch at integer pixels, so a scene
// image drawn in the top-left part of a larger (scaled) image works as is; sizes come from the library's own images.
//   1 depth:  scene depth (t0, full size) -> view-space depth at half size (the nearest of each 2x2: no halo at edges)
//   2 main:   half-size view depth (t0) -> visibility (r) + view depth (g)   [XeGTAO_MainPass, normals from depth]
//   3 blur:   (visibility, depth) (t0) -> the same, blurred along pc.a.xy, depth-aware (gfx-host: in place of
//             XeGTAO's edge-packed denoiser; two passes, x then y)
//   4 apply:  blurred (t0, half size) + scene depth (t1, full size) -> rgb = visibility (the pipeline multiplies it into
//             the scene image: dst x src), a depth-aware upsample
// Conventions as XeGTAO: screen y down, view z positive forward, NDCToViewMul = (2 tan(fov_x/2), -2 tan(fov_y/2)).
layout(push_constant) uniform P { vec4 a; vec4 b; } pc;
layout(location = 0) out vec4 o;
layout(binding = 0) uniform sampler2D t0;
#if AO_PASS == 1 || AO_PASS == 4
layout(binding = 1) uniform sampler2D t1;
// pc.a.z, pc.a.w: depthLinearizeMul, depthLinearizeAdd (XeGTAO DepthUnpackConsts, here positive); pc.b.w > 0.5: a
// reversed depth (1 near, 0 far)
float lin_depth(float d) {
    if (pc.b.w > 0.5) d = 1.0 - d;
    return pc.a.z / max(pc.a.w - d, 1e-7);
}
#endif

#if AO_PASS == 1
void main() {   // (t1 is bound to the same depth; unused)
    ivec2 m = textureSize(t0, 0) - 1, p = ivec2(gl_FragCoord.xy) * 2;
    float z = lin_depth(texelFetch(t0, min(p, m), 0).r);
    z = min(z, lin_depth(texelFetch(t0, min(p + ivec2(1, 0), m), 0).r));
    z = min(z, lin_depth(texelFetch(t0, min(p + ivec2(0, 1), m), 0).r));
    z = min(z, lin_depth(texelFetch(t0, min(p + ivec2(1, 1), m), 0).r));
    o = vec4(z, 0.0, 0.0, 1.0);
}
#endif

#if AO_PASS == 2
// pc.a = (tan(fov_x/2), tan(fov_y/2), effect radius (view units), final value power)
// pc.b = (slice count, steps per slice, falloff range, unused)
const float PI = 3.1415926535, PI_HALF = 1.5707963268;
float fast_acos(float x) {   // XeGTAO_FastACos
    float ax = abs(x), r = -0.156583 * ax + PI_HALF;
    r *= sqrt(max(1.0 - ax, 0.0));
    return x >= 0.0 ? r : PI - r;
}
vec2 vsize;
vec3 view_pos(vec2 sp, float z) {   // XeGTAO_ComputeViewspacePosition
    return vec3((vec2(pc.a.x * 2.0, pc.a.y * -2.0) * sp + vec2(-pc.a.x, pc.a.y)) * z, z);
}
float fetch_z(ivec2 p) { return texelFetch(t0, clamp(p, ivec2(0), ivec2(vsize) - 1), 0).r; }
vec4 calc_edges(float c, float l, float r, float t, float b) {   // XeGTAO_CalculateEdges
    vec4 e = vec4(l, r, t, b) - c;
    float slr = (e.y - e.x) * 0.5, stb = (e.w - e.z) * 0.5;
    vec4 adj = e + vec4(slr, -slr, stb, -stb);
    e = min(abs(e), abs(adj));
    return clamp(1.25 - e / (c * 0.011), 0.0, 1.0);
}
vec3 calc_normal(vec4 e, vec3 c, vec3 l, vec3 r, vec3 t, vec3 b) {   // XeGTAO_CalculateNormal
    vec4 acc = clamp(vec4(e.x * e.z, e.z * e.y, e.y * e.w, e.w * e.x) + 0.01, 0.0, 1.0);
    l = normalize(l - c); r = normalize(r - c); t = normalize(t - c); b = normalize(b - c);
    return normalize(acc.x * cross(l, t) + acc.y * cross(t, r) + acc.z * cross(r, b) + acc.w * cross(b, l));
}
void main() {
    vsize = vec2(textureSize(t0, 0));
    vec2 px = 1.0 / vsize;
    ivec2 pc_ = ivec2(gl_FragCoord.xy);
    vec2 sp = (vec2(pc_) + 0.5) * px;
    float z = fetch_z(pc_), lz = fetch_z(pc_ + ivec2(-1, 0)), rz = fetch_z(pc_ + ivec2(1, 0));
    float tz = fetch_z(pc_ + ivec2(0, -1)), bz = fetch_z(pc_ + ivec2(0, 1));
    vec4 edges = calc_edges(z, lz, rz, tz, bz);
    vec3 nrm = calc_normal(edges, view_pos(sp, z), view_pos(sp + vec2(-px.x, 0), lz), view_pos(sp + vec2(px.x, 0), rz),
                           view_pos(sp + vec2(0, -px.y), tz), view_pos(sp + vec2(0, px.y), bz));
    float vz = z * 0.99999;
    vec3 cpos = view_pos(sp, vz), vvec = normalize(-cpos);
    float radius = pc.a.z * 1.457;                       // XE_GTAO_DEFAULT_RADIUS_MULTIPLIER
    float frange = pc.b.z * radius, ffrom = radius * (1.0 - pc.b.z);
    float fmul = -1.0 / frange, fadd = ffrom / frange + 1.0;
    float slices = max(pc.b.x, 1.0), steps = max(pc.b.y, 1.0);
    // (spatial noise only: interleaved gradient noise; XeGTAO uses a Hilbert-curve + R2 sequence, also over time)
    float n0 = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
    float n1 = fract(n0 * 1.6180339887 + 0.5 * fract(gl_FragCoord.x * 0.7548776662 + gl_FragCoord.y * 0.56984029));
    float ssr = radius / (vz * pc.a.x * 2.0 * px.x);    // screen-space radius in pixels
    float vis = clamp((10.0 - ssr) / 100.0, 0.0, 1.0) * 0.5;
    float minS = 1.3 / ssr;
    for (float sl = 0.0; sl < slices; sl++) {
        float phi = (sl + n0) / slices * PI, cphi = cos(phi), sphi = sin(phi);
        vec2 omega = vec2(cphi, -sphi) * ssr;
        vec3 dir = vec3(cphi, sphi, 0.0);
        vec3 odir = dir - dot(dir, vvec) * vvec;
        vec3 axis = normalize(cross(odir, vvec));
        vec3 pn = nrm - axis * dot(nrm, axis);
        float sgn = sign(dot(odir, pn)), pnl = length(pn);
        float cn = clamp(dot(pn, vvec) / pnl, 0.0, 1.0);
        float n = sgn * fast_acos(cn);
        float lo0 = cos(n + PI_HALF), lo1 = cos(n - PI_HALF), h0c = lo0, h1c = lo1;
        for (float st = 0.0; st < steps; st++) {
            float sn = fract(n1 + (sl + st * steps) * 0.6180339887498948482);
            float s = (st + sn) / steps;
            s = s * s + minS;                                  // XE_GTAO_DEFAULT_SAMPLE_DISTRIBUTION_POWER 2
            vec2 off = round(s * omega);
            vec2 p0 = sp + off * px, p1 = sp - off * px;
            vec3 d0 = view_pos(p0, fetch_z(ivec2(p0 * vsize))) - cpos;
            vec3 d1 = view_pos(p1, fetch_z(ivec2(p1 * vsize))) - cpos;
            float l0 = length(d0), l1 = length(d1);
            float w0 = clamp(l0 * fmul + fadd, 0.0, 1.0), w1 = clamp(l1 * fmul + fadd, 0.0, 1.0);
            float s0 = mix(lo0, dot(d0 / max(l0, 1e-6), vvec), w0), s1 = mix(lo1, dot(d1 / max(l1, 1e-6), vvec), w1);
            h0c = max(h0c, s0);
            h1c = max(h1c, s1);
        }
        pnl = mix(pnl, 1.0, 0.05);
        float h0 = -fast_acos(h1c), h1 = fast_acos(h0c);
        float ia0 = (cn + 2.0 * h0 * sin(n) - cos(2.0 * h0 - n)) / 4.0;
        float ia1 = (cn + 2.0 * h1 * sin(n) - cos(2.0 * h1 - n)) / 4.0;
        vis += pnl * (ia0 + ia1);
    }
    vis /= slices;
    vis = max(0.03, pow(clamp(vis, 0.0, 1.0), pc.a.w));
    o = vec4(vis, z, 0.0, 1.0);
}
#endif

#if AO_PASS == 3
// pc.a.xy: the direction (1, 0) or (0, 1)
void main() {
    ivec2 m = textureSize(t0, 0) - 1, p = ivec2(gl_FragCoord.xy), d = ivec2(pc.a.xy);
    vec2 c = texelFetch(t0, p, 0).rg;
    float sum = c.r, ws = 1.0, k = 1.0 / max(c.g * 0.02, 1e-6);
    for (int i = 1; i <= 3; i++)
        for (int sgn = -1; sgn <= 1; sgn += 2) {
            vec2 s = texelFetch(t0, clamp(p + d * i * sgn, ivec2(0), m), 0).rg;
            float w = exp(-0.3 * float(i * i)) * clamp(1.0 - abs(s.g - c.g) * k, 0.0, 1.0);
            sum += s.r * w, ws += w;
        }
    o = vec4(sum / ws, c.g, 0.0, 1.0);
}
#endif

#if AO_PASS == 4
// pc.b.x: strength (0 none, 1 full); t1: the scene depth at full size
void main() {
    ivec2 p = ivec2(gl_FragCoord.xy), m = textureSize(t0, 0) - 1;
    float z = lin_depth(texelFetch(t1, min(p, textureSize(t1, 0) - 1), 0).r);
    ivec2 h = (p - 1) / 2;
    vec2 f = (vec2(p) + 0.5) * 0.5 - 0.5 - vec2(h);
    float sum = 0.0, ws = 0.0;
    for (int j = 0; j < 2; j++)
        for (int i = 0; i < 2; i++) {
            vec2 s = texelFetch(t0, clamp(h + ivec2(i, j), ivec2(0), m), 0).rg;
            float bw = (i == 1 ? f.x : 1.0 - f.x) * (j == 1 ? f.y : 1.0 - f.y);
            float w = max(bw, 1e-3) / (1e-3 + abs(s.g - z) / max(z, 1e-6));
            sum += s.r * w, ws += w;
        }
    float v = ws > 0.0 ? sum / ws : 1.0;
    o = vec4(vec3(mix(1.0, v, clamp(pc.b.x, 0.0, 1.0))), 1.0);
}
#endif
