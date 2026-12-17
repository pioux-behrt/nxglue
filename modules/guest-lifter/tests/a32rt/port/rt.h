// tests/a32rt/port/rt.h: the smallest port rt.h src/a32 compiles against (CONTRACTS r5 draft, section 2 for a32).
// SPDX-License-Identifier: MIT
#pragma once
#include <stdio.h>
#include <stdlib.h>
#include "cpu.h"
#define LOG(...) fprintf(stderr, __VA_ARGS__)
#define FATAL(...) (fprintf(stderr, "FATAL: " __VA_ARGS__), exit(3))
#define GUEST_LO 0x00200000ull
#define GUEST_HI 0x100000000ull
#define HLE_BASE 0x08000000ull
#define HLE_SIZE 0x00100000ull
typedef void (*HostFn)(Cpu *c);
typedef struct Module { const char *name; uint64_t base, size, text_off, text_size; } Module;
extern Module g_modules[4];
extern int g_nmodules;
Module *loader_module(const char *name);
const char *loader_symbol_at(uint64_t addr, uint64_t *offset);
