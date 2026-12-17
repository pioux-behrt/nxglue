// gfx-host: transform feedback layouts (xfb.c).
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "maxwell/shader.h"  // (MaxwellXfb)

// The capture layout of a vertex stage from its control section (GLSLC's, 0x838 bytes); false: it captures nothing,
// or in a layout not seen yet (logged). Called by nvnProgramSetShaders(Ext) (objects.c), kept with the program.
bool nvn_xfb_decode(const uint8_t *ctl, MaxwellXfb *x);
