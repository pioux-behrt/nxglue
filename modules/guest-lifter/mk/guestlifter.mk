# mk/guestlifter.mk: the shared `make gen` rules (CONTRACTS.md section 4). SPDX-License-Identifier: MIT
#
# A port Makefile sets what it wants to change, then `include $(GUESTLIFTER_ROOT)/mk/guestlifter.mk`:
#   GUESTLIFTER_ROOT      the vendored copy (default third_party/guest-lifter), a checkout, or an SDK bundle's tools/guest-lifter
#   GUESTLIFTER_INCDIR   its headers (default $(GUESTLIFTER_ROOT)/include; an SDK bundle: its include/)
#   GUESTLIFTER_PROFILE  the port's profile (default guestlifter.profile)
#   GUESTLIFTER_GENERATOR  glgen (the only value): the C++ generator (modules/guest-lifter/glgen,  no Python in a
#                        user's distribution). The Python generator (py: guestlifter/gen.py, gen32.py) was deleted 11-25
#   GUESTLIFTER_GLGEN    the glgen binary: $(NXGLUE_SDK_HOST)/tools/glgen/glgen with an SDK bundle, else
#                        build/guestlifter/glgen, which this mk builds from $(GUESTLIFTER_GLGEN_DIR) with GUESTLIFTER_CXX
#                        (default g++; the demangler is glgen's own, glgen/demangle.cpp: any C++ runtime)
#   GUESTLIFTER_TOOL     what reads the profile (`glgen profile`) and checks module_alias (`glgen modalias`), at parse
#                        time and in make gen: GUESTLIFTER_GLGEN when it is there and has the profile reader, else
#                        build/guestlifter/glgen, built at parse time when missing or older (tools/glgen-local.sh,
#                        about 6 s). No Python runs in a build ()
#   ARCH / PLATFORM      target (default: this host); a cross ARCH gets its own generated-<arch>* folder. The mk reads
#                        ARCH but never assigns it (GUESTLIFTER_ARCH is the value it uses); it sets PLATFORM if unset
#   GENCOLDSPLIT         command-line override of the profile's coldsplit (glgen --cold-split: cold functions over N lines as pieces)
#   REGS VLOCAL GENCOLD GENCOLD_KEEP PREEMPT FNPROF   command-line overrides of the profile's regs / vlocal / gencold /
#                        gencold_keep / preempt / fnprof (A/B arms without a second profile)
#   COLDMODE             command-line override of the profile's coldmode (optnone | licm)
#   EXCL                 idiom (default for arch = a64) | exact (default for a32): R6, matched LDXR/STXR retry loops become one
#                        host atomic (glgen --excl idiom; excl_addr / excl_val not updated for them). Default on since owner
#                        item lift-relax-excl (11-27); EXCL=exact in a port Makefile keeps the CAS loops (research/lift-overhead-20261127.md 3.2)
#   FP_EXACT FP_EXACT_LIST  command-line overrides of the profile's fp_exact (exact | relaxed) / fp_exact_list (a local
#                        file, never committed: functions lifted the other way; glgen --fp-list). x86 --vlocal form only
#   FP_COUNT=1           exactness fix-up counters (glgen --fp-count; exact builds; GL_FP_COUNT_OUT=<file> at run time)
#   GUESTLIFTER_JOBS     generator --jobs (same output; default 1)
#   GUESTLIFTER_GEN      output folder (default generated[-<arch>][-<regs>[-vl]][-nce], the v021 import's naming)
#   EXEC                 lifted (default) | native: NCE (M17), guest code runs natively on an aarch64 Linux target;
#                        the generator also writes the site table (--nce-table) and the runtime header holds the NCE patcher.
#                        The lifted library is built whole either way ; a port opts in per build (O4). glgen has
#                        no --nce-table yet (the Python generator that wrote it was deleted 11-25): make gen refuses it
# It gives:
#   guestlifter-gen      generate every profile module present under the profile's exefs folder
#   guestlifter-check    tools/check.sh: the vendored copy matches its pin (third_party/guest-lifter.pin); with a
#                        library checkout (no copy) it names the checkout. GUESTLIFTER_REV: the commit either way
#   GUESTLIFTER_CFLAGS   -I for the CPU headers (cpu.h cpu_local.h simd.h simd_fp.h hooks.h)
#   GUESTLIFTER_RT_HEADER  guestlifter_rt.h: the runtime is header-only (r13). The port's ONE
#                        implementing file (`#define GUESTLIFTER_RT_IMPLEMENTATION` + `#include "guestlifter_rt.h"`) is
#                        compiled with the port's runtime include path (CONTRACTS.md 2) + GUESTLIFTER_CFLAGS +
#                        GUESTLIFTER_RT_CFLAGS; there is no list of runtime sources any more. With EXEC=native
#                        GUESTLIFTER_CFLAGS adds -Iinclude/guestlifter/rt/nce -DGUESTLIFTER_NCE=1 (the header then holds
#                        the NCE patcher) and GUESTLIFTER_NCE_SRCS is the one assembly file src/nce/nce_a64.S (an SDK
#                        bundle ships it built instead: GUESTLIFTER_NCE_LIB); GUESTLIFTER_EXEC = the mode in effect
#   GUESTLIFTER_RT_SRCS  (r13 transition, deprecated) src/guestlifter_rt.c, the library's implementing file, for a port
#                        not switched yet: its pre-r13 rule compiles $(GUESTLIFTER_RT_SRCS) with its runtime include path +
#                        GUESTLIFTER_CFLAGS (+ GUESTLIFTER_RT_CFLAGS); that one file is its implementing file. A switched port
#                        (own runtime/guestlifter_rt.c) never lists it (G0 lifter-rt-impl). Empty in an SDK bundle (no src/)
#   GUESTLIFTER_GAMELIB_SRCS  the library files GAMELIB_ID must hash (glgen sources + headers + profile + patch table)
#   GUESTLIFTER_GEN, GUESTLIFTER_MODULES, GUESTLIFTER_PREFIX, GUESTLIFTER_REGS, GUESTLIFTER_VLOCAL, GUESTLIFTER_SIMD,
#   GUESTLIFTER_ARCH, GUESTLIFTER_PREEMPT, GUESTLIFTER_FNPROF
#   GUESTLIFTER_GUEST_ARCH    the profile's arch: a64 (gen.py) or a32 (guestlifter/a32/gen32.py, r4). With a32
#                        GUESTLIFTER_CFLAGS is -I include/guestlifter/a32 (cpu32.h ...), regs is mem only and EXEC=native
#                        is refused. Every implementing file holds the A32 runtime layer (r21; r5 draft:
#                        include/guestlifter/rt/a32: dispatch32, sjlj32, divide32, svc32, fnprof32)
#   GUESTLIFTER_RT_CFLAGS     (r21) what the port adds to the flags it compiles its implementing file and its runtime code with,
#                        after its runtime include path, the same for every guest kind (one runtime object serves an app's
#                        A64 and A32 units): -I include/guestlifter (cpu.h: the A64 Cpu, the view of SVC handlers and
#                        HLE32_VIA64 bodies) -I include/guestlifter/a32 (cpu32_state.h) -I include/guestlifter/rt/a32 (hle32.h).
#                        Generated code never gets it
#   GUESTLIFTER_A32_CFLAGS    (r21, a32) -DGUESTLIFTER_A32=1: what an A32 unit's own runtime code (and the game code entry)
#                        adds; never the implementing file (guestlifter_rt.h refuses it); empty for a64
#   GUESTLIFTER_A32_HLE       (r5 draft, a32) include/guestlifter/rt/a32/hle32_symbols.txt: the generic SDK hle list the A32 layer implements
#   GUESTLIFTER_ALIASES       (r10) the profile's module_alias modules (not lifted: guestlifter-gen checks each is a
#                        copy of its target with glgen modalias, leaves <gen>/<alias>/ without C and writes
#                        alias.txt there); GUESTLIFTER_LIFTED_MODULES = GUESTLIFTER_MODULES without them.
#   GUESTLIFTER_ALIAS_PAIRS   (r17) "<alias>=<target> ..." for the runtime: the port hands it to gl_module_alias_set before
#                        dispatch_init (the dispatcher: the alias may have no game code, gl_module_alias(), an entry into
#                        its text names it; the port skips the alias's init/fini). Was a -D in GUESTLIFTER_RT_CFLAGS
#                        (r10-r16): one runtime now serves every port unit of an app
#   GUESTLIFTER_COLDMODE the coldmode in effect; GUESTLIFTER_GEN_CC(<cc>,<flags>,<src>,<out>,<log>) the shell command a
#                        port's generated-file compile rule runs: with licm, a file holding cold-giant marks goes through
#                        tools/coldcc.sh (GENOPT, -mllvm -disable-licm-promotion, capped, optnone fallback, one log line);
#                        otherwise (and for every other file) plain `<cc> <flags> -c <src> -o <out>`. The port hashes
#                        GUESTLIFTER_COLDMODE into GAMELIB_ID (generated C is the same in both modes)
#   GUESTLIFTER_PIN_GENARGS   the generator arguments for the profile's pinned values that differ from its defaults
#                        (adr_table, jt_window, mod0_seeds, guest_syms, ret_regs, preempt): what a port's install-time
#                        build passes next to its own --hle / --regs (no --vlocal / --cold-lines / --simd)

GUESTLIFTER_ROOT     ?= third_party/guest-lifter
GUESTLIFTER_PROFILE ?= guestlifter.profile
# the lifter's headers (an SDK bundle keeps them in its include/, beside the other libraries' headers)
GUESTLIFTER_INCDIR  ?= $(GUESTLIFTER_ROOT)/include
# glgen's sources: glgen/ of the lifter dir (modules/guest-lifter/glgen in the monorepo, glgen-home; glgen/ in an SDK bundle)
GUESTLIFTER_GLGEN_DIR ?= $(GUESTLIFTER_ROOT)/glgen
GUESTLIFTER_JOBS    ?= 1
GUESTLIFTER_GENERATOR ?= glgen
, := ,
GUESTLIFTER_CXX     ?= g++
GL_GLGEN_LOCAL      := build/guestlifter/glgen
GUESTLIFTER_GLGEN   ?= $(if $(NXGLUE_SDK_HOST),$(NXGLUE_SDK_HOST)/tools/glgen/glgen,$(GL_GLGEN_LOCAL))
GL_GLGEN_DEPS       := $(wildcard $(GUESTLIFTER_GLGEN_DIR)/*.cpp $(GUESTLIFTER_GLGEN_DIR)/*.hpp $(GUESTLIFTER_GLGEN_DIR)/*/*.cpp $(GUESTLIFTER_GLGEN_DIR)/*/*.hpp $(GUESTLIFTER_GLGEN_DIR)/third_party/llvm-demangle/*.h $(GUESTLIFTER_GLGEN_DIR)/third_party/llvm-demangle/*.def) \
  $(GUESTLIFTER_ROOT)/tools/gamebuild/sha256.h $(GUESTLIFTER_ROOT)/tools/glgen-local.sh
# a glgen that answers `profile --rev` (the profile revision it reads)
GL_TOOL_REV = $(if $(wildcard $(1)),$(shell $(1) profile --rev 2>/dev/null))
ifeq ($(origin GUESTLIFTER_TOOL),undefined)
GUESTLIFTER_TOOL := $(if $(call GL_TOOL_REV,$(GUESTLIFTER_GLGEN)),$(GUESTLIFTER_GLGEN),$(GL_GLGEN_LOCAL))
# the local glgen is stale when it answers another revision than the profile reader source in this tree (a key added
# without a rebuild: proposal glgen-stale-profile-reader); tests/test_profile_rev.sh keeps the rev moving with the keys
GL_SRC_REV := $(shell sed -n 's/^constexpr int PROFILE_REV = \([0-9][0-9]*\);.*/\1/p' $(GUESTLIFTER_GLGEN_DIR)/profile.cpp 2>/dev/null)
GL_LOCAL_REV := $(call GL_TOOL_REV,$(GL_GLGEN_LOCAL))
GL_GLGEN_STALE :=
ifeq ($(GUESTLIFTER_TOOL),$(GL_GLGEN_LOCAL))
ifeq ($(GL_LOCAL_REV),)
GL_GLGEN_STALE := 1
endif
ifneq ($(GL_SRC_REV),)
ifneq ($(GL_LOCAL_REV),$(GL_SRC_REV))
GL_GLGEN_STALE := 1
endif
endif
endif
ifneq ($(GL_GLGEN_STALE),)
GL_TOOL_BUILT := $(shell echo "guest-lifter: building $(GL_GLGEN_LOCAL) (the profile reader, tools/glgen-local.sh)" >&2; \
  sh $(GUESTLIFTER_ROOT)/tools/glgen-local.sh '$(GUESTLIFTER_CXX)' $(GL_GLGEN_LOCAL) $(GUESTLIFTER_ROOT) $(GUESTLIFTER_GLGEN_DIR) >&2 && echo ok)
ifneq ($(GL_TOOL_BUILT),ok)
$(error guest-lifter: could not build $(GL_GLGEN_LOCAL) from $(GUESTLIFTER_GLGEN_DIR) with GUESTLIFTER_CXX=$(GUESTLIFTER_CXX) (above); the build reads guestlifter.profile with it)
endif
endif
endif
ifneq ($(GUESTLIFTER_GENERATOR),glgen)
$(error guest-lifter: GUESTLIFTER_GENERATOR=$(GUESTLIFTER_GENERATOR): glgen only (the Python generator, py, was deleted 11-25))
endif

GL_PROF := $(GUESTLIFTER_TOOL) profile $(GUESTLIFTER_PROFILE)
GL_GET   = $(shell $(GL_PROF) get $(1))

ifeq ($(origin PLATFORM),undefined)
GL_UNAME := $(shell uname -s)
PLATFORM := $(if $(filter Darwin,$(GL_UNAME)),macos,$(if $(filter Linux,$(GL_UNAME)),linux,windows))
endif
GL_HOSTARCH := $(patsubst arm64,aarch64,$(shell uname -m))
GL_ARCH := $(or $(ARCH),$(GL_HOSTARCH))
GUESTLIFTER_ARCH := $(GL_ARCH)
# The floor as compile flags for lifted code built with no on-device probe (owner 11-27; tools/gamebuild/cpuprobe.h
# CP_FLOOR_*_CFLAGS, the same table as gamebuild's floor refusal; rcpc not in the flags). A port compiles its generated
# code with GENARCH ?= $(GUESTLIFTER_GENARCH) (never -mcpu=generic / plain armv8-a); GENCPU / GENARCH still override.
GL_CPUPROBE_H := $(GUESTLIFTER_ROOT)/tools/gamebuild/cpuprobe.h
GUESTLIFTER_FLOOR_CFLAGS_X86 := $(shell sed -n 's/^\#define CP_FLOOR_X86_CFLAGS "\(.*\)"$$/\1/p' $(GL_CPUPROBE_H) 2>/dev/null)
GUESTLIFTER_FLOOR_CFLAGS_A64 := $(shell sed -n 's/^\#define CP_FLOOR_A64_CFLAGS "\(.*\)"$$/\1/p' $(GL_CPUPROBE_H) 2>/dev/null)
ifeq ($(strip $(GUESTLIFTER_FLOOR_CFLAGS_X86)),)
$(error guest-lifter: no CP_FLOOR_X86_CFLAGS in $(GL_CPUPROBE_H))
endif
GUESTLIFTER_FLOOR_ZIGFLAGS_X86 := $(shell sed -n 's/^\#define CP_FLOOR_X86_ZIGFLAGS "\(.*\)"$$/\1/p' $(GL_CPUPROBE_H) 2>/dev/null)
GUESTLIFTER_FLOOR_ZIGFLAGS_A64 := $(shell sed -n 's/^\#define CP_FLOOR_A64_ZIGFLAGS "\(.*\)"$$/\1/p' $(GL_CPUPROBE_H) 2>/dev/null)
# (recursive: CC may be set after this include, e.g. shared/toolchain.mk's zig cc; a CC with "zig" in it gets zig's spelling)
GL_GA_Z = $(if $(findstring zig,$(CC)),ZIG,C)
GUESTLIFTER_GENARCH ?= $(if $(filter aarch64,$(GL_ARCH)),$(GUESTLIFTER_FLOOR_$(GL_GA_Z)FLAGS_A64),$(if $(filter x86_64,$(GL_ARCH)),$(GUESTLIFTER_FLOOR_$(GL_GA_Z)FLAGS_X86)))

REGS         ?= $(call GL_GET,regs)
VLOCAL       ?= $(call GL_GET,vlocal)
FP_EXACT     ?= $(call GL_GET,fp_exact)
FP_EXACT_LIST ?= $(call GL_GET,fp_exact_list)
FP_COUNT     ?= 0
GENCOLD      ?= $(call GL_GET,gencold)
GENCOLD_KEEP ?= $(call GL_GET,gencold_keep)
COLDMODE     ?= $(call GL_GET,coldmode)
GENCOLDSPLIT ?= $(call GL_GET,coldsplit)
ifeq ($(filter optnone licm,$(COLDMODE)),)
$(error guest-lifter: COLDMODE=$(COLDMODE): optnone or licm)
endif
GUESTLIFTER_COLDMODE := $(COLDMODE)
GUESTLIFTER_COLDCC   := $(GUESTLIFTER_ROOT)/tools/coldcc.sh
# (the mark the generator writes on cold giants; a file without it compiles plainly in either mode)
GL_COLDMARK := optnone, noinline
GUESTLIFTER_GEN_CC = $(if $(filter licm,$(GUESTLIFTER_COLDMODE)),if grep -q '$(GL_COLDMARK)' $(3); then COLDCC_LOG=$(5) sh $(GUESTLIFTER_COLDCC) $(3) $(4) '$(1)' $(2); else $(1) $(2) -c $(3) -o $(4); fi,$(1) $(2) -c $(3) -o $(4))
PREEMPT      ?= $(call GL_GET,preempt)
FNPROF       ?= $(call GL_GET,fnprof)
GUESTLIFTER_REGS := $(REGS)
ifeq ($(VLOCAL),auto)
GUESTLIFTER_VLOCAL := $(if $(and $(filter linux,$(PLATFORM)),$(filter x86_64,$(GL_ARCH)),$(filter-out mem,$(REGS))),1,0)
else
GUESTLIFTER_VLOCAL := $(VLOCAL)
endif
GL_SIMD := $(call GL_GET,simd)
GUESTLIFTER_SIMD := $(if $(filter auto,$(GL_SIMD)),$(if $(filter aarch64,$(GL_ARCH)),asm,c),$(GL_SIMD))
GUESTLIFTER_PREFIX  := $(call GL_GET,prefix)
GUESTLIFTER_MODULES := $(shell $(GL_PROF) modules | cut -d' ' -f1)
GL_ALIAS_PAIRS      := $(shell $(GL_PROF) aliases | tr ' ' '=')
GUESTLIFTER_ALIASES := $(foreach p,$(GL_ALIAS_PAIRS),$(firstword $(subst =, ,$(p))))
GUESTLIFTER_LIFTED_MODULES := $(filter-out $(GUESTLIFTER_ALIASES),$(GUESTLIFTER_MODULES))
GL_EXEFS    := $(call GL_GET,exefs)
# (hle = lib:<path>: a file of this library, <path> under GUESTLIFTER_ROOT, so a port that builds from the library
# checkout names the generic list without a copy)
# (lib:include/<p> is under GUESTLIFTER_INCDIR: an SDK bundle keeps the headers in its include/, the monorepo under GUESTLIFTER_ROOT/include)
GL_HLE      := $(patsubst lib:%,$(GUESTLIFTER_ROOT)/%,$(patsubst lib:include/%,$(GUESTLIFTER_INCDIR)/%,$(call GL_GET,hle)))
GL_HLE_MODS := $(call GL_GET,hle_modules)
# (hle_keep: the names of the hle list whose lifted body is kept as hle_<symbol>__lifted, glgen --hle-keep, CONTRACTS r18;
# same path forms as hle)
GL_HLE_KEEP := $(patsubst lib:%,$(GUESTLIFTER_ROOT)/%,$(patsubst lib:include/%,$(GUESTLIFTER_INCDIR)/%,$(call GL_GET,hle_keep)))
GL_PATCHES  := $(call GL_GET,patches)
GL_RETREGS  := $(call GL_GET,ret_regs)
GL_SYMS     := $(call GL_GET,guest_syms)
GL_ADR      := $(call GL_GET,adr_table)
GL_JTW      := $(call GL_GET,jt_window)
GL_ADRW     := $(call GL_GET,adr_window)
GL_MOD0     := $(call GL_GET,mod0_seeds)
# SDK binding (CONTRACTS r9): GUESTLIFTER_SDKBIND = the sdkbind output folder (sdkbind.local, local: names and
# addresses of the user's dump); empty = no SDK rows (gen's arguments unchanged). Its hle-<module>.txt is a second
# --hle list for that module; GUESTLIFTER_SDKBIND_KEEP=1 (dual builds) adds --hle-keep. thunks.c goes into the game
# code library (GUESTLIFTER_SDKBIND_SRCS).
GL_SDKBIND_KEY := $(call GL_GET,sdk_bind)
GL_SDKPRUNE := $(call GL_GET,sdk_prune)
GUESTLIFTER_SDKBIND ?=
GUESTLIFTER_SDKBIND_KEEP ?= 0
GUESTLIFTER_SDKBIND_SRCS := $(if $(GUESTLIFTER_SDKBIND),$(GUESTLIFTER_SDKBIND)/thunks.c)
ifneq ($(GL_SDKPRUNE),0)
$(warning guest-lifter: sdk_prune = $(GL_SDKPRUNE): reserved for step S3, nothing is pruned)
endif
GL_PREEMPT  := $(PREEMPT)
ifeq ($(filter entry lean loop_edge,$(GL_PREEMPT)),)
$(error guest-lifter: PREEMPT=$(GL_PREEMPT): entry, lean or loop_edge)
endif
GUESTLIFTER_PREEMPT := $(GL_PREEMPT)
GL_FNPROF   := $(FNPROF)
ifeq ($(filter on off,$(GL_FNPROF)),)
$(error guest-lifter: FNPROF=$(GL_FNPROF): on or off)
endif
GUESTLIFTER_FNPROF := $(GL_FNPROF)
GL_GUEST := $(call GL_GET,arch)
GUESTLIFTER_GUEST_ARCH := $(GL_GUEST)
EXCL ?= $(if $(filter a32,$(GL_GUEST)),exact,idiom)
ifeq ($(filter exact idiom,$(EXCL)),)
$(error guest-lifter: EXCL=$(EXCL): exact or idiom)
endif
ifeq ($(GL_GUEST),a32)
ifneq ($(REGS),mem)
$(error guest-lifter: REGS=$(REGS): arch = a32 has regs = mem only)
endif
endif
ifeq ($(GL_GUEST)-$(EXCL),a32-idiom)
$(error guest-lifter: EXCL=idiom is AArch64 only (the profile has arch = a32))
endif
GL_LIBSIG   := $(call GL_GET,libsig)
GL_LLM      := $(call GL_GET,llm_names)

EXEC ?= lifted
ifeq ($(filter lifted native,$(EXEC)),)
$(error guest-lifter: EXEC=$(EXEC): lifted or native)
endif
ifeq ($(EXEC)-$(GL_GUEST),native-a32)
$(error guest-lifter: EXEC=native is AArch64 only (the profile has arch = a32))
endif
ifeq ($(EXEC),native)
ifneq ($(GL_ARCH)-$(PLATFORM),aarch64-linux)
$(error guest-lifter: EXEC=native needs an aarch64 Linux target (ARCH=$(GL_ARCH) PLATFORM=$(PLATFORM)))
endif
endif
GUESTLIFTER_EXEC := $(EXEC)

GL_GEN_BASE := generated$(if $(filter-out $(GL_HOSTARCH),$(GL_ARCH)),-$(GL_ARCH))
GUESTLIFTER_GEN ?= $(GL_GEN_BASE)$(if $(filter-out mem,$(REGS)),-$(REGS)$(if $(filter 1,$(GUESTLIFTER_VLOCAL)),-vl))$(if $(filter native,$(EXEC)),-nce)$(if $(filter relaxed,$(FP_EXACT))$(FP_EXACT_LIST),-fp$(if $(filter relaxed,$(FP_EXACT)),rx,ex)$(if $(FP_EXACT_LIST),l))$(if $(filter 1,$(FP_COUNT)),-fpc)

GL_GENARGS := --simd $(GUESTLIFTER_SIMD) \
  $(if $(filter relaxed,$(FP_EXACT)),--fp-exact relaxed) $(if $(FP_EXACT_LIST),--fp-list $(abspath $(FP_EXACT_LIST))) $(if $(filter 1,$(FP_COUNT)),--fp-count) \
  $(if $(filter-out mem,$(REGS)),--regs $(REGS) $(if $(filter 1,$(GUESTLIFTER_VLOCAL)),--vlocal) $(if $(filter-out entry,$(GL_PREEMPT)),--preempt $(GL_PREEMPT)) $(if $(filter on,$(GL_FNPROF)),--fnprof)) \
  $(if $(filter-out 0,$(GENCOLD)),--cold-lines $(GENCOLD) $(if $(GENCOLD_KEEP),--cold-keep $(abspath $(GENCOLD_KEEP))) $(if $(filter-out 0,$(GENCOLDSPLIT)),--cold-split $(GENCOLDSPLIT))) \
  $(if $(filter-out 8,$(GL_RETREGS)),--ret-regs $(GL_RETREGS)) \
  $(if $(filter off,$(GL_SYMS)),--no-guest-syms) \
  $(if $(filter off,$(GL_ADR)),--no-adr-table) \
  $(if $(filter-out 64,$(GL_JTW)),--jt-window $(GL_JTW)) \
  $(if $(filter-out 48,$(GL_ADRW)),--adr-window $(GL_ADRW)) \
  $(if $(filter keep,$(GL_MOD0)),--mod0-seeds) \
  $(if $(filter-out 0 1,$(GUESTLIFTER_JOBS)),--jobs $(GUESTLIFTER_JOBS)) \
  $(if $(filter native,$(EXEC)),--nce-table) \
  $(if $(filter idiom,$(EXCL)),--excl idiom)

GUESTLIFTER_PIN_GENARGS := $(strip $(if $(filter off,$(GL_ADR)),--no-adr-table) \
  $(if $(filter-out 64,$(GL_JTW)),--jt-window $(GL_JTW)) $(if $(filter-out 48,$(GL_ADRW)),--adr-window $(GL_ADRW)) $(if $(filter keep,$(GL_MOD0)),--mod0-seeds) \
  $(if $(filter off,$(GL_SYMS)),--no-guest-syms) $(if $(filter-out 8,$(GL_RETREGS)),--ret-regs $(GL_RETREGS)) \
  $(if $(and $(filter-out mem,$(REGS)),$(filter-out entry,$(GL_PREEMPT))),--preempt $(GL_PREEMPT)) \
  $(if $(and $(filter-out mem,$(REGS)),$(filter on,$(GL_FNPROF))),--fnprof) \
  $(if $(filter idiom,$(EXCL)),--excl idiom))

# GUESTLIFTER_PATHMAP (12-04 guest-cache, owner: "all builds of a particular game with a particular lifter should share one cache
# entry"): the guest objects name no build path. Debug info would otherwise record the port tree (DW_AT_comp_dir), the GEN dir
# (a gate's B=build/<gate>-new/gen), the lifter include dir (an SDK bundle path with its version) and the zig install, so the same
# lifted code compiled in two trees gave two different objects (code bytes equal, debug sections not) and no shared cache entry.
# The later map wins (clang), so the specific ones follow the tree map. Paths only: code and data bytes are unchanged.
# GUESTLIFTER_PATHMAP= (empty) turns it off.
GUESTLIFTER_PATHMAP ?= -ffile-prefix-map=$(CURDIR)=. $(if $(GUESTLIFTER_GEN),-ffile-prefix-map=$(abspath $(GUESTLIFTER_GEN))=gen \
  $(if $(filter /%,$(GUESTLIFTER_GEN)),,-ffile-prefix-map=$(GUESTLIFTER_GEN)=gen)) -ffile-prefix-map=$(abspath $(GUESTLIFTER_INCDIR))=/guestlifter-include \
  $(if $(NXGLUE_ZIG),-ffile-prefix-map=$(abspath $(dir $(NXGLUE_ZIG)))=/zig)
GUESTLIFTER_CFLAGS  := -I$(GUESTLIFTER_INCDIR)/guestlifter$(if $(filter native,$(EXEC)), -I$(GUESTLIFTER_INCDIR)/guestlifter/rt/nce -DGUESTLIFTER_NCE=1) $(GUESTLIFTER_PATHMAP)
GUESTLIFTER_RT_HEADER := guestlifter_rt.h
# r13 transition: the pre-r13 port rule compiles this one implementing file (it was dispatch.c + fnprof.c); deleted
# once no port lists it (tools/sdk/lifter_rt_check.sh counts them)
GUESTLIFTER_RT_SRCS := $(wildcard $(GUESTLIFTER_ROOT)/src/guestlifter_rt.c)
# r21 (owner 12-13: one app holds A64 and A32 units): the implementing file is guest-kind neutral, the same flags for every
# guest kind: the A64 headers, the A32 CPU headers and the A32 runtime layer's (it always holds both layers). Port code of an
# A32 unit adds GUESTLIFTER_A32_CFLAGS (never the implementing file: guestlifter_rt.h refuses it)
GUESTLIFTER_RT_CFLAGS := -I$(GUESTLIFTER_INCDIR)/guestlifter -I$(GUESTLIFTER_INCDIR)/guestlifter/a32 -I$(GUESTLIFTER_INCDIR)/guestlifter/rt/a32
GUESTLIFTER_A32_CFLAGS :=
# EXEC=native: the patcher's assembly (an SDK bundle ships it built: its mk/nxglue.mk sets GUESTLIFTER_NCE_LIB)
GUESTLIFTER_NCE_SRCS := $(if $(filter native,$(EXEC)),$(wildcard $(GUESTLIFTER_ROOT)/src/nce/nce_a64.S))
# the patch option: patches = none | <file>.tsv (the data form, glgen/patches.cpp). A <file>.py table is refused.
# <file>_local.tsv next to a .tsv, when present, is a second table (a port's never-committed local rows, e.g. addresses
# from the user's own dump: the port's .gitignore keeps it out)
GL_PATCHES_LOCAL := $(if $(filter %.tsv,$(GL_PATCHES)),$(wildcard $(basename $(GL_PATCHES))_local.tsv))
GL_PATCH_ARG := $(if $(filter none,$(GL_PATCHES)),--no-patches,$(if $(filter %.tsv,$(GL_PATCHES)),--patches $(abspath $(GL_PATCHES))$(if $(GL_PATCHES_LOCAL), --patches $(abspath $(GL_PATCHES_LOCAL)))))
# (refused when generating, not at parse time: a build from generated C already there still works)
GL_GEN_REFUSE := $(if $(filter %.py,$(GL_PATCHES)),patches = $(GL_PATCHES): glgen reads the data form (game_patches.tsv) or none; the .py form went with the Python generator (deleted 11-25))$(if $(filter-out lifted,$(EXEC))$(GL_LIBSIG)$(GL_LLM),EXEC=native (--nce-table)$(,) libsig and llm_names are not in glgen yet (the Python generator that had them was deleted 11-25))
GL_GEN_CMD = $(GUESTLIFTER_GLGEN) a64
GL_GEN_DEP = $(filter $(GL_GLGEN_LOCAL),$(GUESTLIFTER_GLGEN))
GL_GEN_ENV =
# GAMELIB_ID hashes the generator that makes the C: glgen's own sources (GUESTLIFTER_GLGEN_DIR and its layer folders */,
# the demangler third_party/llvm-demangle, sha256.h, how it is built); the patch table is an input too. Contents only: the checkout path is never hashed (ports `cat` these files).
GL_GLGEN_SRCS := $(sort $(wildcard $(GUESTLIFTER_GLGEN_DIR)/*.cpp $(GUESTLIFTER_GLGEN_DIR)/*.hpp $(GUESTLIFTER_GLGEN_DIR)/*/*.cpp $(GUESTLIFTER_GLGEN_DIR)/*/*.hpp $(GUESTLIFTER_GLGEN_DIR)/third_party/llvm-demangle/*.h $(GUESTLIFTER_GLGEN_DIR)/third_party/llvm-demangle/*.def)) $(GUESTLIFTER_ROOT)/tools/gamebuild/sha256.h $(GUESTLIFTER_ROOT)/tools/glgen-local.sh
ifeq ($(filter %/gen.cpp,$(GL_GLGEN_SRCS)),)
$(error guest-lifter: no glgen sources in $(GUESTLIFTER_GLGEN_DIR): GAMELIB_ID would not name the generator)
endif
GUESTLIFTER_GAMELIB_SRCS := $(GL_GLGEN_SRCS) $(addprefix $(GUESTLIFTER_INCDIR)/guestlifter/,cpu.h cpu_local.h simd.h simd_fp.h) \
  $(addprefix $(GUESTLIFTER_ROOT)/,$(if $(filter licm,$(GUESTLIFTER_COLDMODE)),tools/coldcc.sh)) $(GUESTLIFTER_PROFILE) \
  $(if $(filter %.tsv,$(GL_PATCHES)),$(GL_PATCHES) $(GL_PATCHES_LOCAL)) $(FP_EXACT_LIST)

# arch = a32 (r4; runtime layer r5 draft): the a32 frontend, glgen a32 (glgen/a32, the byte-identical port of the retired
# gen32.py, gen-cpp P4; gen32.py deleted 11-25). It takes --hle, --cold-lines / --cold-keep and --no-guest-syms only
# (struct mode, no SIMD choice: its output is the same C for every host), so the a64 values above are replaced.
ifeq ($(GL_GUEST),a32)
GL_GEN_REFUSE :=
GL_GEN_CMD = $(GUESTLIFTER_GLGEN) a32
GL_GEN_DEP = $(filter $(GL_GLGEN_LOCAL),$(GUESTLIFTER_GLGEN))
GL_GEN_ENV =
GL_PATCH_ARG :=
GUESTLIFTER_VLOCAL := 0
GUESTLIFTER_SIMD := none
GL_GENARGS := $(if $(filter-out 0,$(GENCOLD)),--cold-lines $(GENCOLD) $(if $(GENCOLD_KEEP),--cold-keep $(abspath $(GENCOLD_KEEP)))) \
  $(if $(filter off,$(GL_SYMS)),--no-guest-syms)
GUESTLIFTER_PIN_GENARGS := $(strip $(if $(filter off,$(GL_SYMS)),--no-guest-syms))
GUESTLIFTER_CFLAGS  := -I$(GUESTLIFTER_INCDIR)/guestlifter/a32 $(GUESTLIFTER_PATHMAP)
GUESTLIFTER_A32_CFLAGS := -DGUESTLIFTER_A32=1
GUESTLIFTER_A32_HLE := $(GUESTLIFTER_INCDIR)/guestlifter/rt/a32/hle32_symbols.txt
# GAMELIB_ID hashes the generator that makes the C: glgen's own sources (as for a64; an SDK bundle ships them in its
# tools/guest-lifter/glgen), the a32 CPU headers and the profile.
GL_GLGEN_SRCS := $(sort $(wildcard $(GUESTLIFTER_GLGEN_DIR)/*.cpp $(GUESTLIFTER_GLGEN_DIR)/*.hpp $(GUESTLIFTER_GLGEN_DIR)/*/*.cpp $(GUESTLIFTER_GLGEN_DIR)/*/*.hpp $(GUESTLIFTER_GLGEN_DIR)/third_party/llvm-demangle/*.h $(GUESTLIFTER_GLGEN_DIR)/third_party/llvm-demangle/*.def)) $(GUESTLIFTER_ROOT)/tools/gamebuild/sha256.h $(GUESTLIFTER_ROOT)/tools/glgen-local.sh
ifeq ($(filter %/gen.cpp,$(GL_GLGEN_SRCS)),)
$(error guest-lifter: no glgen sources in $(GUESTLIFTER_GLGEN_DIR): GAMELIB_ID would not name the generator)
endif
GUESTLIFTER_GAMELIB_SRCS := $(GL_GLGEN_SRCS) $(addprefix $(GUESTLIFTER_INCDIR)/,guestlifter/a32/cpu32.h guestlifter/a32/cpu32_state.h \
  guestlifter/a32/guest32.h guestlifter/a32/crypto32.h) $(GUESTLIFTER_PROFILE)
endif

# r17: the pairs go to the runtime at run time (gl_module_alias_set; the nxglue port unit's .module_aliases), never as a -D
GUESTLIFTER_ALIAS_PAIRS := $(GL_ALIAS_PAIRS)

.PHONY: guestlifter-gen guestlifter-check guestlifter-info guestlifter-glgen
guestlifter-glgen: $(GL_GLGEN_LOCAL)
$(GL_GLGEN_LOCAL): $(GL_GLGEN_DEPS)
	sh $(GUESTLIFTER_ROOT)/tools/glgen-local.sh '$(GUESTLIFTER_CXX)' $@ $(GUESTLIFTER_ROOT)

guestlifter-gen: $(GL_GEN_DEP)
	@$(if $(GL_GEN_REFUSE),echo "guest-lifter: $(GL_GEN_REFUSE)"; exit 2)
	@$(GL_PROF) check
	@set -e; $(GL_PROF) modules | while read m b; do \
	  if [ ! -f "$(GL_EXEFS)/$$m" ]; then echo "guest-lifter: $(GL_EXEFS)/$$m absent, skipped"; continue; fi; \
	  al=$$($(GL_PROF) aliases | awk -v m="$$m" '$$1 == m {print $$2}'); \
	  if [ -n "$$al" ]; then \
	    $(GUESTLIFTER_TOOL) modalias "$(GL_EXEFS)/$$m" "$(GL_EXEFS)/$$al" || \
	      { echo "guest-lifter: module_alias $$m=$$al: $$m is not a copy of $$al (above): remove the key"; exit 1; }; \
	    mkdir -p "$(GUESTLIFTER_GEN)/$$m"; find "$(GUESTLIFTER_GEN)/$$m" -maxdepth 1 -name '*.c' -delete; \
	    echo "$$al" > "$(GUESTLIFTER_GEN)/$$m/alias.txt"; \
	    echo "guest-lifter: $$m = $$al (module_alias): not lifted"; continue; \
	  fi; \
	  [ ! -f "$(GUESTLIFTER_GEN)/$$m/alias.txt" ] || mv -f "$(GUESTLIFTER_GEN)/$$m/alias.txt" "$(GUESTLIFTER_GEN)/$$m/alias.txt.old"; \
	  hle=; case " $(GL_HLE_MODS) " in *" $$m "*) hle="$(if $(GL_HLE),--hle $(GL_HLE))$(if $(GL_HLE_KEEP), --hle-keep $(GL_HLE_KEEP))";$(if $(GL_HLE), [ -f "$(GL_HLE)" ] || { echo "guest-lifter: profile hle = $(GL_HLE): no such file ($$m would lose its hle list)"; exit 1; };)$(if $(GL_HLE_KEEP), [ -f "$(GL_HLE_KEEP)" ] || { echo "guest-lifter: profile hle_keep = $(GL_HLE_KEEP): no such file"; exit 1; };); esac; \
	  $(if $(GUESTLIFTER_SDKBIND),sb="$(GUESTLIFTER_SDKBIND)/hle-$$m.txt"; [ -f "$$sb" ] && hle="$$hle --hle $$sb$(if $(filter 1,$(GUESTLIFTER_SDKBIND_KEEP)), --hle-keep $$sb)";) \
	  nm=; for kv in "--libsig-names=$(GL_LIBSIG)" "--llm-names=$(GL_LLM)"; do t=$${kv#*=}; t=$$(echo "$$t" | sed "s/{module}/$$m/g"); \
	    [ -z "$$t" ] && continue; if [ -f "$$t" ]; then nm="$$nm $${kv%%=*} $$t"; else echo "guest-lifter: $$t absent, $${kv%%=*} off for $$m"; fi; done; \
	  echo "guest-lifter: gen $$m $$b -> $(GUESTLIFTER_GEN)/$$m"; \
	  $(GL_GEN_ENV) $(GL_GEN_CMD) \
	    $$m "$(GL_EXEFS)/$$m" $$b "$(GUESTLIFTER_GEN)/$$m" $$hle $(strip $(GL_GENARGS))$$nm $(GL_PATCH_ARG) < /dev/null; \
	done

# guestlifter-check: a vendored copy (GUESTLIFTER_ROOT = third_party/guest-lifter) must match its pin (tools/check.sh;
# a missing pin fails there). A port that builds from the library checkout itself (GUESTLIFTER_ROOT = an nxglue
# monorepo's modules/guest-lifter: no copy in the port) has nothing to compare; the rule names the checkout.
# GUESTLIFTER_REV: the pin's commit for a vendored copy, else the checkout's (a port's build-info line).
GUESTLIFTER_VENDORED := $(filter third_party/guest-lifter,$(patsubst %/,%,$(GUESTLIFTER_ROOT)))
GUESTLIFTER_REV = $(if $(GUESTLIFTER_VENDORED),$(shell sed -n 's/^commit //p' third_party/guest-lifter.pin 2>/dev/null | cut -c1-8),$(shell git -C $(GUESTLIFTER_ROOT) rev-parse --short=8 HEAD 2>/dev/null))
guestlifter-check:
ifneq ($(GUESTLIFTER_VENDORED),)
	@sh $(GUESTLIFTER_ROOT)/tools/check.sh .
else
	@test -f $(GUESTLIFTER_ROOT)/mk/guestlifter.mk || { echo "guestlifter-check: $(GUESTLIFTER_ROOT) is not a guest-lifter checkout"; exit 1; }
	@echo "guestlifter-check: the library checkout $(GUESTLIFTER_ROOT) ($(GUESTLIFTER_REV), version $$(cat $(GUESTLIFTER_ROOT)/VERSION)): no vendored copy"
endif

guestlifter-info:
	@echo "prefix $(GUESTLIFTER_PREFIX) modules $(GUESTLIFTER_MODULES)$(if $(GL_ALIAS_PAIRS), aliases $(GL_ALIAS_PAIRS)) gen $(GUESTLIFTER_GEN) args $(strip $(GL_GENARGS))"
	@echo "exec $(GUESTLIFTER_EXEC)$(if $(GUESTLIFTER_NCE_SRCS), nce $(GUESTLIFTER_NCE_SRCS))"
	@echo "values guest $(GL_GUEST) arch $(GL_ARCH) regs $(REGS) vlocal $(GUESTLIFTER_VLOCAL) simd $(GUESTLIFTER_SIMD) gencold $(GENCOLD)$(if $(GENCOLD_KEEP), gencold_keep $(GENCOLD_KEEP)) coldmode $(GUESTLIFTER_COLDMODE) preempt $(GL_PREEMPT)$(if $(filter relaxed,$(FP_EXACT)), fp_exact relaxed)$(if $(FP_EXACT_LIST), fp_exact_list $(FP_EXACT_LIST))$(if $(filter 1,$(FP_COUNT)), fp_count 1)"
	@echo "pinned $(GUESTLIFTER_PIN_GENARGS)"
	@echo "generator $(GUESTLIFTER_GENERATOR) $(strip $(GL_GEN_CMD)) $(GL_PATCH_ARG)"

# tools/gamebuild build profile (CONTRACTS r6 draft): make guestlifter-gamebuild-profile
include $(GUESTLIFTER_ROOT)/mk/gamebuild.mk
