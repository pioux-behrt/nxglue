// src/plat/cpu_x86.h: does this CPU (and OS) run x86-64-v3 code (AVX2, FMA, BMI2)? SPDX-License-Identifier: MIT
// CPUID + XGETBV directly instead of __builtin_cpu_supports: that builtin needs libgcc's __cpu_model /
// __cpu_indicator_init, which zig's compiler_rt does not carry (zig cc toolchain, 11-25). Same answer: the CPU
// flags plus the OS saving the AVX state (XCR0 bits 1-2), as libgcc checks.
#ifndef SYSHOST_PLAT_CPU_X86_H
#define SYSHOST_PLAT_CPU_X86_H
#if defined(__x86_64__)
#include <cpuid.h>
#include <stdbool.h>
static inline bool hh_plat_cpu_x86v3(void) {
    unsigned a, b, c, d;
    if (!__get_cpuid(1, &a, &b, &c, &d)) return false;
    if (!(c & bit_FMA) || !(c & bit_AVX) || !(c & bit_OSXSAVE)) return false;
    unsigned lo, hi;
    __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
    (void)hi;
    if ((lo & 6u) != 6u) return false;
    if (!__get_cpuid_count(7, 0, &a, &b, &c, &d)) return false;
    return (b & bit_AVX2) && (b & bit_BMI2);
}
#endif
#endif
