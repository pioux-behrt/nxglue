# shared/toolchain.mk: the one compiler choice for nxglue libraries, the SDK bundle and the ports that include
# mk/nxglue.mk (owner 11-25: zig cc on all OSes; C is gnu23, C++ is c++23). SPDX-License-Identifier: MIT
# Included by every module Makefile (shared/ travels with a module built alone) and by mk/nxglue.mk.
#   NXGLUE_TOOLCHAIN  zig (default) | system (the old way: CC/CXX as the caller or make gives them, clang for gfx-host)
#   NXGLUE_ZIG        the zig binary (default ~/nxglue-deps/zig/<version>/<host arch>-linux/zig, pinned by sha256 in
#                     tools/sdk/fetch-zig.sh; list ~/nxglue-deps in BUILDSLOT_SYNC)
#   NXGLUE_GLIBC      the glibc floor the Linux targets link against (2.35, README release floor)
#   NXGLUE_ZTARGET    the zig target (default <ARCH>-linux-gnu.<NXGLUE_GLIBC>; e.g. x86_64-windows-gnu, aarch64-macos,
#                     aarch64-linux-android.30)
#   NXGLUE_ANDROID_SYSROOT  the bionic sysroot slice an Android target compiles and links against (default
#                     ~/nxglue-deps/android/sysroot-r30, installed by tools/ci/build-deps.sh --android; plan windows-android D2)
#   CSTD / CXXSTD     the language flags of our own code (third-party code keeps the -std its Makefile rule names)
# A CC/CXX given on the command line or in the environment still wins (origin not "default").
ifndef NXGLUE_TOOLCHAIN_MK
NXGLUE_TOOLCHAIN_MK := 1
NXGLUE_ZIGCC := $(abspath $(dir $(lastword $(MAKEFILE_LIST))))/zig-cc
NXGLUE_ZIG_VERSION := 0.17.0
NXGLUE_TOOLCHAIN ?= zig
NXGLUE_GLIBC     ?= 2.35
NXGLUE_HOSTARCH  := $(patsubst arm64,aarch64,$(shell uname -m))
# host OS as zig names it (linux, macos, windows: MSYS2 / MINGW shells report MINGW64_NT-...)
NXGLUE_HOSTOS    := $(patsubst Linux,linux,$(patsubst Darwin,macos,$(if $(filter MINGW% MSYS%,$(shell uname -s)),windows,$(shell uname -s))))
NXGLUE_ZIG       ?= $(HOME)/nxglue-deps/zig/$(NXGLUE_ZIG_VERSION)/$(NXGLUE_HOSTARCH)-$(NXGLUE_HOSTOS)/zig$(if $(filter windows,$(NXGLUE_HOSTOS)),.exe)
NXGLUE_TARCH     ?= $(or $(ARCH),$(NXGLUE_HOSTARCH))
# the target: Linux = the glibc floor; macOS = MACOS_MIN when given; Windows = the MinGW ABI (zig's mingw-w64 + UCRT;
# a Linux box cross-builds it with NXGLUE_ZTARGET=x86_64-windows-gnu, plan windows-android D1)
NXGLUE_ZTARGET   ?= $(NXGLUE_TARCH)-$(if $(filter macos,$(NXGLUE_HOSTOS)),macos$(if $(MACOS_MIN),.$(MACOS_MIN)),$(if $(filter windows,$(NXGLUE_HOSTOS)),windows-gnu,linux-gnu.$(NXGLUE_GLIBC)))
CSTD   ?= -std=gnu23
CXXSTD ?= -std=c++23
# NXGLUE_GEN_CSTD: the -std of the generated game code (ports put it in GENFLAGS; owner 11-25: gnu23 there too)
NXGLUE_GEN_CSTD ?= -std=gnu23
ifeq ($(NXGLUE_TOOLCHAIN),zig)
ifeq ($(wildcard $(NXGLUE_ZIG)),)
$(error toolchain.mk: no zig $(NXGLUE_ZIG_VERSION) at $(NXGLUE_ZIG): run tools/sdk/fetch-zig.sh, or set NXGLUE_ZIG=<zig>, or NXGLUE_TOOLCHAIN=system)
endif
# ZIG_GLOBAL_CACHE_DIR: zig keeps compiler_rt / libc stubs / libc++ there; default ~/.cache/zig (per box, rebuilt on a miss)
# zig-cc (next to this file): zig cc / c++ with -fsyntax-only made to work (zig 0.17.0 bug, see the script)
# NXGLUE_ZTDEFS: the target's own defines, the build-level compat point. Windows (mingw-w64 UCRT): gmtime_r / localtime_r /
# strtok_r are declared only with _POSIX_THREAD_SAFE_FUNCTIONS; 64-bit off_t / stat (sys-host syshost_plat_compat.h). Linux: none.
NXGLUE_WINDEFS := -D_POSIX_THREAD_SAFE_FUNCTIONS=200112L -D_FILE_OFFSET_BITS=64
NXGLUE_ZTDEFS = $(if $(findstring -windows-,$(NXGLUE_ZTARGET)),$(NXGLUE_WINDEFS))
# Android (NXGLUE_ZTARGET=aarch64-linux-android.30; plan windows-android D2 / D18: arm64-v8a, minSdk 30, the slice holds API 30
# stubs and crt objects): zig 0.17.0 has no bionic, so the target's libc is the NDK sysroot slice, named by its libc paths
# file (zig-cc --libc; paths relative to the file). shared/zig-cc adds -dynamic and -Wl,-z,max-page-size=16384 to every Android link.
NXGLUE_ANDROID_SYSROOT ?= $(HOME)/nxglue-deps/android/sysroot-r30
NXGLUE_ANDLIBC   = --libc $(NXGLUE_ANDROID_SYSROOT)/libc-aarch64.txt
NXGLUE_ZTLIBC = $(if $(findstring -android,$(NXGLUE_ZTARGET)),$(NXGLUE_ANDLIBC))
# NXGLUE_WINCC: zig cc for x86_64-windows-gnu whatever the build's target, for compile-only checks (make cross-check)
NXGLUE_WINCC = $(NXGLUE_ZIGCC) $(NXGLUE_ZIG) cc -target x86_64-windows-gnu $(NXGLUE_WINDEFS)
NXGLUE_CC   = $(NXGLUE_ZIGCC) $(NXGLUE_ZIG) cc -target $(NXGLUE_ZTARGET) $(NXGLUE_ZTLIBC) $(NXGLUE_ZTDEFS)
NXGLUE_CXX  = $(NXGLUE_ZIGCC) $(NXGLUE_ZIG) c++ -target $(NXGLUE_ZTARGET) $(NXGLUE_ZTLIBC) $(NXGLUE_ZTDEFS)
ifneq ($(findstring -android,$(NXGLUE_ZTARGET)),)
ifeq ($(wildcard $(NXGLUE_ANDROID_SYSROOT)/libc-aarch64.txt),)
$(error toolchain.mk: no Android sysroot at $(NXGLUE_ANDROID_SYSROOT): run tools/ci/build-deps.sh --android ~/nxglue-deps/android, or set NXGLUE_ANDROID_SYSROOT)
endif
endif
NXGLUE_AR  := $(NXGLUE_ZIG) ar
# NXGLUE_CC_ANY: zig cc with no -target, for tools that pass their own --target= (gfx-host tests/nce)
NXGLUE_CC_ANY = $(NXGLUE_ZIGCC) $(NXGLUE_ZIG) cc
ifneq ($(filter default undefined,$(origin CC)),)
CC := $(NXGLUE_CC)
endif
ifneq ($(filter default undefined,$(origin CXX)),)
CXX := $(NXGLUE_CXX)
endif
ifneq ($(filter default undefined,$(origin AR)),)
AR := $(NXGLUE_AR)
endif
else
NXGLUE_CC  := clang
NXGLUE_CXX := clang++
NXGLUE_AR  := ar
NXGLUE_CC_ANY := clang
endif
endif
