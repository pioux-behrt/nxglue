// The guest <-> host pointer layer, shared by generated code (cpu32.h) and the runtime (cpu.h). Every conversion of a
// guest address goes through these. Identity today: the guest's 4 GB window is reserved at host address 0
// (main.c), so a guest pointer is the host pointer. A host-base fallback (macOS, Windows) changes only this file,
// to a base + (uint32_t)a and back.
#pragma once
#include <stdint.h>

#define GP(a) ((uintptr_t)(uint32_t)(a))
#define G2H(a) ((void *)GP(a))
#define H2G(p) ((uint32_t)(uintptr_t)(p))
