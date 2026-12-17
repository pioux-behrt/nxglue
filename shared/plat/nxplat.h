// shared/plat/nxplat.h: the OS primitives every nxglue library may use (research/winand-p2-design-20261214.md).
// SPDX-License-Identifier: MIT
// Header-only, static functions (the shared/profile model): each module that includes a topic header gets its own private
// copy, so two libraries in one process never share a symbol. Callers include the topic headers (nxplat_vm.h,
// nxplat_thread.h, nxplat_time.h, nxplat_proc.h, nxplat_dl.h, nxplat_fs.h); each includes the one back end of the target
// OS. OS checks (_WIN32, __ANDROID__, __linux__, __APPLE__) live here and in the back ends only (ratchet: ratchet.sh).
// Linux / Android: nxplat_vm.h, nxplat_thread.h, nxplat_dl.h and nxplat_fs.h use GNU extensions (memfd, mremap, affinity,
// RTLD_DEFAULT, dladdr, nftw): the file defines _GNU_SOURCE before its first include (else a clear #error).
#pragma once
#if defined(_WIN32)
#define NXPLAT_WIN 1
#define NXPLAT_POSIX 0
#else
#define NXPLAT_WIN 0
#define NXPLAT_POSIX 1
#endif
#if defined(__ANDROID__)
#define NXPLAT_ANDROID 1
#else
#define NXPLAT_ANDROID 0
#endif
#if defined(__linux__) && !defined(__ANDROID__)
#define NXPLAT_LINUX 1
#else
#define NXPLAT_LINUX 0
#endif
#if defined(__APPLE__)
#define NXPLAT_MACOS 1
#else
#define NXPLAT_MACOS 0
#endif
// NXPLAT_EXE: a program file's suffix; NXPLAT_ZIG_TARGET: the zig target of the machine this is built for (the
// player's machine builds its game code library for it: setup engine {target}, winand P3)
#if NXPLAT_WIN
#define NXPLAT_EXE ".exe"
#else
#define NXPLAT_EXE ""
#endif
#if NXPLAT_WIN && defined(__x86_64__)
#define NXPLAT_ZIG_TARGET "x86_64-windows-gnu"
#elif NXPLAT_WIN && defined(__aarch64__)
#define NXPLAT_ZIG_TARGET "aarch64-windows-gnu"
#elif NXPLAT_ANDROID && defined(__aarch64__)
#define NXPLAT_ZIG_TARGET "aarch64-linux-android"
#elif NXPLAT_LINUX && defined(__x86_64__)
#define NXPLAT_ZIG_TARGET "x86_64-linux-gnu"
#elif NXPLAT_LINUX && defined(__aarch64__)
#define NXPLAT_ZIG_TARGET "aarch64-linux-gnu"
#elif NXPLAT_MACOS && defined(__aarch64__)
#define NXPLAT_ZIG_TARGET "aarch64-macos"
#elif NXPLAT_MACOS && defined(__x86_64__)
#define NXPLAT_ZIG_TARGET "x86_64-macos"
#else
#define NXPLAT_ZIG_TARGET NULL   // (unknown: the engine passes "native")
#endif
#if NXPLAT_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN 1
#endif
#ifndef NOMINMAX
#define NOMINMAX 1
#endif
#endif
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// every primitive is a static function: unused ones cost nothing and never warn
#define NXPLAT_FN static inline __attribute__((unused))
// "not on this OS" (a back end that cannot do it, e.g. mremap off Linux); other failures are -1 / NULL
#define NXPLAT_ENOTSUP (-2)
