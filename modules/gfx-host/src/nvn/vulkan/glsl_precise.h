// SPDX-License-Identifier: MIT
// (pica-vk G4) GLSL -> SPIR-V for a guest GPU front end inside the core (src/pica): shaders.c, without the rest of
// the backend's headers. Stage 0 vertex, 1 fragment, 2 compute.
#pragma once
#include <stddef.h>
#include <stdint.h>

// SPIR-V words (malloc'd, *nwords set), or NULL (the error logged with the source): shaderc at optimisation level
// zero, NoContraction on every stage, cached in cache/spirv like the backend's own shaders (its own entries)
uint32_t *vk_glsl_to_spirv_precise(const char *src, int stage, const char *name, size_t *nwords);
