// gfx-host: the present path's rotated copy (src/api/rotate.c): one sample of the source.
// SPDX-License-Identifier: MIT
#version 450
layout(set = 0, binding = 0) uniform sampler2D src;
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 o;
void main() { o = texture(src, uv); }
