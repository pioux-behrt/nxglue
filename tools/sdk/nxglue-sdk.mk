# mk/nxglue.mk (nxglue SDK bundle, SDK mode): what a port includes to LINK nxglue. SPDX-License-Identifier: MIT
# Source: tools/sdk/nxglue-sdk.mk in the nxglue monorepo (installed by tools/sdk/mksdk.sh). A port never builds the
# libraries: it links the archives under $(NXGLUE_SDK)/lib (owner 11-21). To test a library change against a port, build
# a local bundle from a monorepo worktree (`nxglue-sdk dev <worktree>`) and point NXGLUE_SDK at it.
#   NXGLUE_SDK ?= $(abspath ../../build/sdk/$(NXGLUE_TRIPLE))     (required; the bundle root: a monorepo port, the bundle of its tree)
#   NXGLUE_SDK_HOST ?= $(NXGLUE_SDK)      the bundle of the build machine (its tools) when cross-building
#   NXGLUE_USE := port [sys-host-movie] [imgui]      (a port; or any subset of: core binders gfx-host sys-host input-host
#                 guest-lifter rt rt-bridge audio-sdl input-sdl imgui port-config, for a tool or an older port)
#   include $(NXGLUE_SDK)/mk/nxglue.mk
# Gives the source mode's names: NXGLUE_CFLAGS, NXGLUE_LIBS (link order), NXGLUE_INC_<part>, NXGLUE_LIB_<part>, plus
#   NXGLUE_RT_INC (core/rt compat + binders + include, the old NXRT_INC order), NXGLUE_IMGUI_INC / _LIB,
#   NXGLUE_PORT_CONFIG_INC / _LIB, NXGLUE_FONTS_DIR, NXGLUE_LICENSES_DIR, NXGLUE_GEN_SETTINGS, NXGLUE_PROCS_TXT, NXGLUE_PROCS_LEAF_TXT, NXGLUE_SDK_VERSION,
#   NXGLUE_SDK_COMMIT, NXGLUE_SDK_TRIPLE, NXGLUE_SDK_LOCAL (1 = an override or a .local bundle: never landable),
#   NXGLUE_SDK_ABI (NXGLUE_ABI, the one library version), NXGLUE_SDK_DEFS (-D lines for the binary's stamp),
#   GUESTLIFTER_* (the bundle's lifter; guestlifter.mk is included when NXGLUE_USE has guest-lifter; the runtime is
#   the header guestlifter_rt.h, GUESTLIFTER_NCE_LIB the prebuilt NCE assembly),
#   GUESTLIFTER_PIN (the pin a vendored copy had: a GAMELIB_ID line that greps it keeps its value), GUESTLIFTER_LIFTER_ID,
#   NXGLUE_GUARD_CFLAGS (-MMD -MP: the dep files the guard reads), NXGLUE_GUARD_LDFLAGS (the linker's input list) and the
#   `sdk-guard` target (add your final outputs as its prerequisites: `sdk-guard: $(B)/$(EXE)`); it writes $(B)/sdk-guard.ok;
#   NXGLUE_GUARD_ALSO (build dirs whose outputs this build links: the app link, the other units' build dirs; tools/ports/app.sh).

# (the includer keeps its default goal: the targets below, and guestlifter.mk's, never become the first target)
NXGLUE_SAVED_DEFAULT_GOAL := $(.DEFAULT_GOAL)
# the compiler choice (zig cc, gnu23 / c++23; the monorepo shared/toolchain.mk): NXGLUE_CC, NXGLUE_CXX, NXGLUE_GEN_CSTD, ...
# A cross bundle (x86_64-windows) names its target first (mk/sdk-target.mk: NXGLUE_ZTARGET)
-include $(dir $(lastword $(filter %/nxglue.mk nxglue.mk,$(MAKEFILE_LIST))))sdk-target.mk
include $(dir $(lastword $(filter %/nxglue.mk nxglue.mk,$(MAKEFILE_LIST))))toolchain.mk
# ---- guard layer 1 (make time): no monorepo variable, a real bundle, not inside a git work tree
NXGLUE_SDK_FORBID := NXGLUE_DIR GFXHOST_DIR SYSHOST_DIR INPUTHOST_DIR AUDIOHOST_DIR GUESTLIFTER_DIR GFXHOST_LIB SYSHOST_LIB INPUTHOST_LIB NXRT_DIR

$(foreach v,$(NXGLUE_SDK_FORBID),$(if $(filter undefined,$(origin $(v))),,$(error nxglue SDK: $(v) is set ($(origin $(v))): a port links the SDK bundle and never names a library checkout; delete $(v))))
ifeq ($(strip $(NXGLUE_SDK)),)
$(error nxglue SDK: NXGLUE_SDK is empty (set it to an SDK bundle: `make sdk` of the monorepo tree, or `nxglue-sdk dev <worktree>`))
endif
# (read before the override below: after it, $(origin NXGLUE_SDK) is always "override" and a command-line bundle
# would not be stamped local)
NXGLUE_SDK_ORIGIN := $(origin NXGLUE_SDK)
override NXGLUE_SDK := $(patsubst %/,%,$(NXGLUE_SDK))
ifeq ($(wildcard $(NXGLUE_SDK)/SDK.json),)
$(error nxglue SDK: $(NXGLUE_SDK)/SDK.json is missing: NXGLUE_SDK must be an SDK bundle (tools/sdk/mksdk.sh), not a checkout)
endif
# (owner 12-08 ports-in-monorepo: `make app` builds the bundle of the tree into <checkout>/build/sdk/<triple>; that one place, ignored by
# git in a monorepo checkout, is a bundle dir too. Anywhere else in a work tree is still refused.)
ifeq ($(shell git -C '$(NXGLUE_SDK)' rev-parse --is-inside-work-tree 2>/dev/null),true)
NXGLUE_SDK_GITTOP := $(realpath $(shell git -C '$(NXGLUE_SDK)' rev-parse --show-toplevel 2>/dev/null))
NXGLUE_SDK_INTREE := $(and $(NXGLUE_SDK_GITTOP),$(filter $(NXGLUE_SDK_GITTOP)/build/sdk/%,$(realpath $(NXGLUE_SDK))),$(wildcard $(NXGLUE_SDK_GITTOP)/modules/gfx-host),$(shell git -C '$(NXGLUE_SDK)' check-ignore -q . && echo ignored))
ifeq ($(NXGLUE_SDK_INTREE),)
$(error nxglue SDK: $(NXGLUE_SDK) is inside a git work tree: a bundle lives in a store, an OUT dir or a monorepo checkout's ignored build/sdk/, never elsewhere in a checkout)
endif
endif
NXGLUE_SDK_HOST ?= $(NXGLUE_SDK)
include $(NXGLUE_SDK)/mk/sdk-vars.mk
# an NXGLUE_SDK from the environment or the command line is an override (local work, gates): stamped local
NXGLUE_SDK_OVERRIDE := $(if $(findstring environment,$(NXGLUE_SDK_ORIGIN))$(findstring command,$(NXGLUE_SDK_ORIGIN)),1,0)
NXGLUE_SDK_LOCAL := $(if $(filter 1,$(NXGLUE_SDK_OVERRIDE) $(NXGLUE_SDK_BUNDLE_LOCAL)),1,0)
ifeq ($(NXGLUE_SDK_OVERRIDE),1)
$(info nxglue SDK: local: NXGLUE_SDK=$(NXGLUE_SDK) ($(NXGLUE_SDK_VERSION)) given by the caller: this build is stamped local)
endif

# ---- parts
NXGLUE_USE ?= core
NXGLUE_KNOWN := core binders gfx-host sys-host sys-host-movie input-host guest-lifter rt rt-bridge audio-sdl input-sdl imgui port-config port
# port: the port entry (libnxglue_port.a, CONTRACTS core/port); it adds every base part (lib-rename S2L F8): rt-bridge, gfx-host,
# port-config (cfg_*), sys-host, input-host, input-sdl and audio-sdl (the r2 defaults) and guest-lifter. A port lists `port`
# plus its optional words only (sys-host-movie, imgui); the base words stay accepted (redundant).
NXGLUE_USE := $(sort $(NXGLUE_USE) $(if $(filter port,$(NXGLUE_USE)),rt-bridge gfx-host port-config sys-host input-host input-sdl audio-sdl guest-lifter))
NXGLUE_USE := $(sort $(NXGLUE_USE) $(if $(filter rt rt-bridge,$(NXGLUE_USE)),core rt) $(if $(filter rt-bridge,$(NXGLUE_USE)),sys-host input-host))
$(foreach u,$(NXGLUE_USE),$(if $(filter $(u),$(NXGLUE_KNOWN)),,$(error nxglue SDK: unknown NXGLUE_USE entry '$(u)' (known: $(NXGLUE_KNOWN)))))
NXGLUE_INCDIR := $(NXGLUE_SDK)/include
NXGLUE_LIBDIR := $(NXGLUE_SDK)/lib
# settings_desc.h + setdesc_conformance.h: ONE copy in include/settings (framework CONTRACTS.md 5); every part whose
# headers include it carries the dir
NXGLUE_INC_settings     := -I$(NXGLUE_INCDIR)/settings -I$(NXGLUE_INCDIR)/plat   # (+ plat: shared/plat, the OS primitives binders use)
NXGLUE_INC_core         := -I$(NXGLUE_INCDIR)/core -I$(NXGLUE_INCDIR)/binders $(NXGLUE_INC_settings)
NXGLUE_INC_binders      := -I$(NXGLUE_INCDIR)/binders -I$(NXGLUE_INCDIR)/core $(NXGLUE_INC_settings)
NXGLUE_INC_gfx-host     := -I$(NXGLUE_INCDIR)/gfx-host $(NXGLUE_INC_settings)
NXGLUE_INC_sys-host     := -I$(NXGLUE_INCDIR)/sys-host $(NXGLUE_INC_settings)
NXGLUE_INC_sys-host-movie := -I$(NXGLUE_INCDIR)/sys-host $(NXGLUE_INC_settings)
NXGLUE_INC_input-host   := -I$(NXGLUE_INCDIR)/input-host -I$(NXGLUE_INCDIR)/input-host/profiles $(NXGLUE_INC_settings)
NXGLUE_INC_guest-lifter := -I$(NXGLUE_INCDIR)/guestlifter
NXGLUE_INC_rt           := -I$(NXGLUE_INCDIR)/rt $(NXGLUE_INC_settings)
NXGLUE_INC_rt-bridge    := -I$(NXGLUE_INCDIR)/rt -I$(NXGLUE_INCDIR)/rt-bridge -I$(NXGLUE_INCDIR)/audio-host $(NXGLUE_INC_settings)
NXGLUE_INC_audio-sdl    := -I$(NXGLUE_INCDIR)/audio-host
NXGLUE_INC_input-sdl    := -I$(NXGLUE_INCDIR)/input-host $(NXGLUE_INC_settings)
NXGLUE_INC_imgui        := -I$(NXGLUE_INCDIR)/imgui -I$(NXGLUE_INCDIR)/imgui/backends
NXGLUE_INC_port-config  := -I$(NXGLUE_INCDIR)/port-config $(NXGLUE_INC_settings)
NXGLUE_INC_port         := -I$(NXGLUE_INCDIR)/port $(NXGLUE_INC_input-host) $(NXGLUE_INC_settings)   # (nxglue_port_a64_sdk.h includes guest/inputhost_sdk.h)
NXGLUE_LIB_core         := $(NXGLUE_LIBDIR)/libnxglue.a
NXGLUE_LIB_gfx-host     := $(NXGLUE_LIBDIR)/libgfxhost.a $(NXGLUE_LIBDIR)/libgfxhost_port.a
# sys-host + audio-host's two archives (the old libsyshost.a GROUP script; it is still in lib/ for old link lines)
NXGLUE_LIB_sys-host     := -Wl,--start-group $(NXGLUE_LIBDIR)/libsyshost_objs.a $(NXGLUE_LIBDIR)/libaudiohost.a $(NXGLUE_LIBDIR)/libaudiohost_core.a -Wl,--end-group
# the movie HLE archive (NXGLUE_USE += sys-host-movie; the port also links FFmpeg: avformat avcodec avutil swscale)
NXGLUE_LIB_sys-host-movie := $(NXGLUE_LIBDIR)/libsyshost_movie.a
NXGLUE_LIB_input-host   := $(NXGLUE_LIBDIR)/libinputhost.a
NXGLUE_LIB_rt           := $(NXGLUE_LIBDIR)/libnxglue_rt.a
NXGLUE_LIB_rt-bridge    := $(NXGLUE_LIBDIR)/libnxglue_rt_bridge.a
NXGLUE_LIB_audio-sdl    := $(NXGLUE_LIBDIR)/libaudiohost_sdl.a
NXGLUE_LIB_input-sdl    := $(NXGLUE_LIBDIR)/libinputhost_sdl.a
NXGLUE_LIB_imgui        := $(NXGLUE_LIBDIR)/libnxglue_imgui.a
NXGLUE_LIB_port-config  := $(NXGLUE_LIBDIR)/libnxglue_port_config.a
NXGLUE_LIB_port         := $(NXGLUE_LIBDIR)/libnxglue_port.a
NXGLUE_CFLAGS := $(sort $(foreach u,$(NXGLUE_USE),$(NXGLUE_INC_$(u))))
NXGLUE_LIBS   := $(foreach u,imgui port port-config rt-bridge rt gfx-host audio-sdl sys-host-movie sys-host input-sdl input-host core,$(if $(filter $(u),$(NXGLUE_USE)),$(NXGLUE_LIB_$(u))))
# the archive files themselves (a link rule's prerequisites)
NXGLUE_LIB_FILES := $(filter %.a,$(NXGLUE_LIBS))
NXGLUE_RT_INC := -I$(NXGLUE_INCDIR)/rt-binders/compat -I$(NXGLUE_INCDIR)/rt-binders -I$(NXGLUE_INCDIR)/rt $(NXGLUE_INC_settings)
NXGLUE_IMGUI_INC := $(NXGLUE_INC_imgui)
NXGLUE_IMGUI_LIB := $(NXGLUE_LIB_imgui)
NXGLUE_PORT_CONFIG_INC := $(NXGLUE_INC_port-config)
NXGLUE_PORT_CONFIG_LIB := $(NXGLUE_LIB_port-config)
NXGLUE_GEN_SETTINGS   := $(NXGLUE_SDK_HOST)/tools/gen_settings.sh
NXGLUE_PROCS_TXT      := $(NXGLUE_SDK)/tools/procs.txt
NXGLUE_PROCS_LEAF_TXT := $(wildcard $(NXGLUE_SDK)/tools/procs-leaf.txt)
NXGLUE_SDKBIND        := $(NXGLUE_SDK_HOST)/tools/sdkbind
# the menu fonts a port packages and the licence texts it ships (instead of third_party/imgui/misc/fonts, third_party/smaa ...)
NXGLUE_FONTS_DIR      := $(NXGLUE_SDK)/share/nxglue/fonts
NXGLUE_LICENSES_DIR   := $(NXGLUE_SDK)/share/nxglue/licenses
NXGLUE_SDK_DEFS := -DNXGLUE_SDK_VERSION='"$(NXGLUE_SDK_VERSION)"' -DNXGLUE_SDK_LOCAL=$(NXGLUE_SDK_LOCAL) -DGAMELIB_LIFTER_ID='"$(GUESTLIFTER_LIFTER_ID)"'

# ---- the lifter: the bundle's tree (one lifter for every port; the generator runs from the build machine's bundle)
# The runtime is header-only (guest-lifter CONTRACTS r13): the port's ONE implementing file defines
# GUESTLIFTER_RT_IMPLEMENTATION and includes guestlifter_rt.h (tools/sdk-guard counts it); EXEC=native links
# GUESTLIFTER_NCE_LIB (the patcher's assembly, prebuilt).
GUESTLIFTER_ROOT    := $(NXGLUE_SDK_HOST)/tools/guest-lifter
GUESTLIFTER_INCDIR := $(NXGLUE_SDK)/include
GUESTLIFTER_PIN    := $(NXGLUE_SDK_HOST)/tools/guest-lifter.pin
ifneq ($(filter guest-lifter,$(NXGLUE_USE)),)
include $(GUESTLIFTER_ROOT)/mk/guestlifter.mk
GUESTLIFTER_NCE_SRCS :=
GUESTLIFTER_NCE_LIB  := $(if $(filter native,$(EXEC)),$(NXGLUE_SDK)/lib/libguestlifter_nce.a)
endif

# ---- guard layers 2 + 4 input: dep files and the linker's input list, then tools/sdk-guard over the build dir
NXGLUE_GUARD_CFLAGS  := -MMD -MP
# The run-ident port commit (core/rt src/ident.c): the link writes the port tree's HEAD (.dirty: tracked changes) as an
# FDO package note, read back by the running process. Evaluated when the link runs; NXGLUE_PORT_REV= overrides (a tree
# without git). Linux targets (GNU ld 2.39+, lld 15+).
NXGLUE_PORT_REV ?= $(shell r=$$(git -C '$(CURDIR)' rev-parse --short=12 HEAD 2>/dev/null) && { [ -z "$$(git -C '$(CURDIR)' status --porcelain --untracked-files=no 2>/dev/null)" ] && echo $$r || echo $$r.dirty; } || echo unknown)
NXGLUE_GUARD_LDFLAGS  = -Wl,--dependency-file=$(abspath $(B))/link.d $(if $(findstring linux,$(NXGLUE_SDK_TRIPLE)),-Xlinker '--package-metadata={"nxglue_port":"$(NXGLUE_PORT_REV)"}')
sdk-guard:
	@python3 -I $(NXGLUE_SDK_HOST)/tools/sdk-guard $(B) --sdk $(NXGLUE_SDK) --sdk $(NXGLUE_SDK_HOST) --tree $(CURDIR) \
	  $(if $(DEPS),--deps $(DEPS)) $(if $(SYSROOT),--deps $(SYSROOT)) $(foreach d,$(NXGLUE_GUARD_ALSO),--also $(d)) \
	  --version $(NXGLUE_SDK_VERSION)$(if $(filter 1,$(NXGLUE_SDK_LOCAL)),+local)
.PHONY: sdk-guard

# ---- the game values table (NxgluePort.values, CONTRACTS core/port 6.6): the port's hand-written runtime/values.tsv
# (the core/rt cheats format) as the C array $(NXGLUE_VALUES_SYM) (NUL-ended text). The port skeleton (mk/nxglue-port.mk)
# names it nxglue_values_tsv_<code> and the port unit carries it (the port leaves .values.table NULL); a port with its own
# Makefile links $(NXGLUE_VALUES_OBJ) and sets `.values = {.table = nxglue_values_tsv}`. Set B before the include.
NXGLUE_VALUES_TSV ?= runtime/values.tsv
NXGLUE_VALUES_SYM ?= nxglue_values_tsv
NXGLUE_VALUES_C   := $(or $(B),build)/gen/nxglue_values_tsv.c
NXGLUE_VALUES_OBJ := $(or $(B),build)/gen/nxglue_values_tsv.o
# the array name is an input too (a kept build dir must regenerate when the name changes): a stamp holding the name is
# rewritten only when it differs, and the .c depends on it
NXGLUE_VALUES_SYMF := $(NXGLUE_VALUES_C).sym
$(NXGLUE_VALUES_SYMF): FORCE
	@mkdir -p $(dir $@)
	@[ "$$(cat $@ 2>/dev/null)" = '$(NXGLUE_VALUES_SYM)' ] || echo '$(NXGLUE_VALUES_SYM)' > $@
.PHONY: FORCE
$(NXGLUE_VALUES_C): $(NXGLUE_VALUES_TSV) $(NXGLUE_VALUES_SYMF)
	@mkdir -p $(dir $@)
	@n=$$(wc -c < $<); [ "$$n" -le 65536 ] || { echo "$<: $$n bytes, a values table is at most 65536" >&2; exit 1; }
	@{ echo '/* generated from $< by the nxglue SDK make rule (mk/nxglue.mk): do not edit */'; \
	   echo 'const char $(NXGLUE_VALUES_SYM)[] = {'; od -An -v -tu1 $< | sed 's/  */,/g; s/^,//; s/$$/,/'; echo '0};'; } > $@.tmp
	@mv -f $@.tmp $@
$(NXGLUE_VALUES_OBJ): $(NXGLUE_VALUES_C)
	$(CC) -c $< -o $@

# ---- the hook rows (NxgluePort.hook_table, CONTRACTS core/port 6.9, core/rt 16): the port's hand-written
# runtime/hooks.tsv as the C array $(NXGLUE_HOOKS_SYM), the same way (the skeleton names it nxglue_hooks_tsv_<code>)
NXGLUE_HOOKS_TSV ?= runtime/hooks.tsv
NXGLUE_HOOKS_SYM ?= nxglue_hooks_tsv
NXGLUE_HOOKS_C   := $(or $(B),build)/gen/nxglue_hooks_tsv.c
NXGLUE_HOOKS_OBJ := $(or $(B),build)/gen/nxglue_hooks_tsv.o
NXGLUE_HOOKS_SYMF := $(NXGLUE_HOOKS_C).sym
$(NXGLUE_HOOKS_SYMF): FORCE
	@mkdir -p $(dir $@)
	@[ "$$(cat $@ 2>/dev/null)" = '$(NXGLUE_HOOKS_SYM)' ] || echo '$(NXGLUE_HOOKS_SYM)' > $@
$(NXGLUE_HOOKS_C): $(NXGLUE_HOOKS_TSV) $(NXGLUE_HOOKS_SYMF)
	@mkdir -p $(dir $@)
	@n=$$(wc -c < $<); [ "$$n" -le 16384 ] || { echo "$<: $$n bytes, a hook table is at most 16384" >&2; exit 1; }
	@{ echo '/* generated from $< by the nxglue SDK make rule (mk/nxglue.mk): do not edit */'; \
	   echo 'const char $(NXGLUE_HOOKS_SYM)[] = {'; od -An -v -tu1 $< | sed 's/  */,/g; s/^,//; s/$$/,/'; echo '0};'; } > $@.tmp
	@mv -f $@.tmp $@
$(NXGLUE_HOOKS_OBJ): $(NXGLUE_HOOKS_C)
	$(CC) -c $< -o $@

# ---- the level select (NxgluePort.warp_levels, CONTRACTS core/port 6.4, sys-host 4.18.1): the port's hand-written
# runtime/warps.tsv as the C array $(NXGLUE_WARPS_SYM), the same way (the skeleton names it nxglue_warps_tsv_<code>)
NXGLUE_WARPS_TSV ?= runtime/warps.tsv
NXGLUE_WARPS_SYM ?= nxglue_warps_tsv
NXGLUE_WARPS_C   := $(or $(B),build)/gen/nxglue_warps_tsv.c
NXGLUE_WARPS_OBJ := $(or $(B),build)/gen/nxglue_warps_tsv.o
NXGLUE_WARPS_SYMF := $(NXGLUE_WARPS_C).sym
$(NXGLUE_WARPS_SYMF): FORCE
	@mkdir -p $(dir $@)
	@[ "$$(cat $@ 2>/dev/null)" = '$(NXGLUE_WARPS_SYM)' ] || echo '$(NXGLUE_WARPS_SYM)' > $@
$(NXGLUE_WARPS_C): $(NXGLUE_WARPS_TSV) $(NXGLUE_WARPS_SYMF)
	@mkdir -p $(dir $@)
	@n=$$(wc -c < $<); [ "$$n" -le 16384 ] || { echo "$<: $$n bytes, a level table is at most 16384" >&2; exit 1; }
	@{ echo '/* generated from $< by the nxglue SDK make rule (mk/nxglue.mk): do not edit */'; \
	   echo 'const char $(NXGLUE_WARPS_SYM)[] = {'; od -An -v -tu1 $< | sed 's/  */,/g; s/^,//; s/$$/,/'; echo '0};'; } > $@.tmp
	@mv -f $@.tmp $@
$(NXGLUE_WARPS_OBJ): $(NXGLUE_WARPS_C)
	$(CC) -c $< -o $@

# ---- the app package's units (owner 12-07 launcher template; owner 12-13: no package of a port alone): a port keeps no
# launcher, AppRun, .desktop or stage script of its own. Its nxglue.profile [launcher] table (tools/launcher/gen-launcher.sh -h:
# port, title, comment, icon, gamedir, ...) is the only input. The skeleton's unit-stage (mk/nxglue-port.mk) is this target:
#   make unit-stage PKG_UNIT=<code> PKG_EXE=<the app's nxglue> PKG_DIR=<the app AppDir> [PKG_DEPS=<deps prefix>] [PKG_ZIG=<zig dir>]
#     [PKG_BUILDER=<builder dir>]   (tools/ports/app.sh APP_STAGE, once per unit; nxglue-stage.sh --unit; PKG_BUILDER: a
#     guest-lifter `make builder` folder for usr/bin/builder/, else it is put together from this bundle's gamebuild / sdkbind /
#     glgen / cpumap.tsv + PKG_ZIG)
#   NXGLUE_PROFILE_FILE ?= nxglue.profile    NXGLUE_PKG_LIFTER ?= a64 (a32: the A32 CPU headers)
#   NXGLUE_PKG_GAMELIB_SRC ?=  (the port's files the setup page compiles with: its gamelib entry, HLE symbol list)
#   NXGLUE_PKG_KIT ?=  (the game-code kit's gamebuild.profile, gamebuild-src/ beside it: staged next to the exe; the port
#     skeleton writes it, mk/nxglue-port.mk)
#   NXGLUE_PKG_FILES ?= README.md LICENSE shader_variants.txt (those that exist: the port's own texts next to the binary; its hash-only
#     shader variant list, gfx-host docs/VARIANT-LISTS.md, read from the unit folder for the install step)
# Test / board / bench launchers come from nxglue-ops launch/launcher-gen.sh (the bundle's tools/launcher/gen-launcher.sh,
# the app's nxglue --port <code>); the app writes the player's own (nxglue --write-launchers).
NXGLUE_LAUNCHER_PROBE := $(NXGLUE_SDK)/tools/launcher/nxlprobe
NXGLUE_STAGE          := $(NXGLUE_SDK_HOST)/tools/nxglue-stage.sh
NXGLUE_PROFILE_FILE    ?= nxglue.profile
NXGLUE_PKG_LIFTER      ?= a64
NXGLUE_PKG_GAMELIB_SRC ?=
NXGLUE_PKG_KIT         ?=
NXGLUE_PKG_FILES       ?= $(wildcard README.md LICENSE shader_variants.txt)
nxglue-unit-stage:
	@[ -n "$(PKG_UNIT)" ] && [ -n "$(PKG_EXE)" ] && [ -n "$(PKG_DIR)" ] || { echo "make unit-stage PKG_UNIT=<code> PKG_EXE=<the app's nxglue> PKG_DIR=<AppDir> [NXGLUE_SDK=<bundle>] [PKG_DEPS=<deps prefix>] [PKG_ZIG=<zig dir>] [PKG_BUILDER=<builder dir>]"; exit 1; }
	NXGLUE_SDK=$(NXGLUE_SDK) $(NXGLUE_STAGE) --appdir $(PKG_DIR) --exe $(PKG_EXE) --profile $(NXGLUE_PROFILE_FILE) --unit $(PKG_UNIT) \
	  $(if $(PKG_DEPS),--deps $(PKG_DEPS)) $(if $(PKG_ZIG),--zig $(PKG_ZIG)) $(if $(PKG_BUILDER),--builder $(PKG_BUILDER)) \
	  $(if $(NXGLUE_PKG_KIT),--kit $(NXGLUE_PKG_KIT)) --lifter $(NXGLUE_PKG_LIFTER) \
	  --gamelib-src "$(NXGLUE_PKG_GAMELIB_SRC)" --files "$(NXGLUE_PKG_FILES)" --probe-bin $(NXGLUE_LAUNCHER_PROBE)
.PHONY: nxglue-unit-stage
.DEFAULT_GOAL := $(NXGLUE_SAVED_DEFAULT_GOAL)
