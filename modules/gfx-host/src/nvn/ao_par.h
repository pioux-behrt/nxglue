// ao_par.h: the ambient occlusion profile value's keys (ao_par.c; read by exec_ao.c, the pass rule action ao).
// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>

// fov (vertical, degrees), near / far, depth (0 auto, 1 std, 2 rev), radius (view units), power, strength (0..1),
// slices / steps (1..8), falloff (0..1), rt (1: ray-traced AO in place of XeGTAO's main pass while ray tracing is
// live), rays (a half-size pixel, 1..16).
typedef struct { float fov, nearp, farp, radius, power, strength, slices, steps, falloff, rays; int depth, rt; } AoPar;

// The defaults (fov 60, near 0.1, far 1000, radius 1, power 2.2, strength 1, slices 2, steps 3, falloff 0.615,
// rays 4, depth auto, rt off).
void ao_par_defaults(AoPar *p);
// Applies "<key>=<value>,..." (s may be NULL) over *p, then makes far > near (far = near * 10000 when it is not).
// A key it does not understand, or a value out of range, leaves *p as it was for that key; the first such
// "key=value" goes into bad (bad may be NULL). Returns how many keys were not understood.
int ao_par_parse(AoPar *p, const char *s, char *bad, size_t badn);
