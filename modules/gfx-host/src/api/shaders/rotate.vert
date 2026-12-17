// gfx-host: the present path's rotated copy (src/api/rotate.c): a triangle over the viewport (the
// destination rectangle); the source coordinate is the destination point turned back q quarter turns clockwise,
// mapped into the source rectangle rect (normalised: u0, v0, u1, v1). Linear in the position, so per-vertex is exact.
// SPDX-License-Identifier: MIT
#version 450
layout(push_constant) uniform P { vec4 rect; int q; } p;
layout(location = 0) out vec2 uv;
void main() {
    vec2 d = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    gl_Position = vec4(d * 2.0 - 1.0, 0.0, 1.0);
    vec2 s = d;
    if (p.q == 1) s = vec2(d.y, 1.0 - d.x);
    else if (p.q == 2) s = vec2(1.0 - d.x, 1.0 - d.y);
    else if (p.q == 3) s = vec2(1.0 - d.y, d.x);
    uv = mix(p.rect.xy, p.rect.zw, s);
}
