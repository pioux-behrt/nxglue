# mk/nxglue-port.mk (nxglue SDK bundle): the port skeleton (shape port-skeleton, owner 12-07). SPDX-License-Identifier: MIT
# Source: tools/sdk/nxglue-port.mk in the nxglue monorepo (tools/sdk/mksdk.sh installs it beside mk/nxglue.mk). It builds one
# port UNIT of the app from the port's own files only: runtime/port.c, its game-unique units, nxglue.profile (with [unit] and
# [launcher]), guestlifter.profile, its patch table and HLE list. A port has no Makefile (owner 12-13: no standalone port
# build; every port runs in the one app, `nxglue --port <code>`); the app build runs this file in the port's folder:
#   make -C ports/<code> -f $(NXGLUE_SDK)/mk/nxglue-port.mk NXGLUE_SDK=<bundle> [ARCH=..] [B=..] <target>
# (tools/ports/app.sh: `make app` / `make app-stage` at the monorepo top; gates build the game code library the same way).
# The unit's values are the typed rows of its nxglue.profile [unit] section:
#   name = example         code name: the game code library example_game.so, its entry example_game_tables
#   game = EXAMPLE         the build table's tag(s): enum { GAME_OTHER, GAME_EXAMPLE } (a list counts on: 1, 2, ...)
#   use = sys-host-movie imgui     the optional parts the unit links (mk/nxglue.mk NXGLUE_USE words; port is always in)
#   extra_bases = subsdk0@0x7003000000   (optional) more module@base for an optional slot the profile does not lift
# Optional make values:
#   NXGLUE_PORT_CODE         the port unit's code, --port <code> (default: the ports/<code> folder name in the monorepo, else the
#                            code name)
#   NXGLUE_PORT_SRCS         the port's units (default runtime/*.c); NXGLUE_PORT_MAIN the one that gets -DGAMELIB_ID (runtime/port.c)
#   NXGLUE_PORT_BASES        "module@base ..." for <MODULE>_BASE (default: guestlifter.profile modules);
#   NXGLUE_PORT_CFLAGS / NXGLUE_PORT_LDLIBS   extra flags for the port's units / the app's link
#   runtime/values.tsv (NXGLUE_VALUES_TSV), when it exists: its object $(NXGLUE_VALUES_OBJ) (array nxglue_values_tsv_<code>)
#   runtime/hooks.tsv (NXGLUE_HOOKS_TSV), when it exists: its object $(NXGLUE_HOOKS_OBJ) (array nxglue_hooks_tsv_<code>)
#   runtime/warps.tsv (NXGLUE_WARPS_TSV), when it exists: its object $(NXGLUE_WARPS_OBJ) (array nxglue_warps_tsv_<code>)
#                            is linked and the port unit carries it (the port leaves .values.table NULL)
# The port unit (ports-in-monorepo U1, core/port CONTRACTS 2.4): the port's own units compile with -DNXGLUE_UNIT=<code>
#   (its HLE / reset rows in its own sections) and runtime/port.c with -DNXGLUE_UNIT_MODULE_ALIASES (guestlifter.profile
#   module_alias pairs); main() is the port archive's. `make unit` builds only the unit (no skeleton units, no link) and
#   writes $(B)/unit.txt for the app link; `make app-link` (tools/ports/app.sh only, in the first unit's folder) links the
#   one executable $(B)/nxglue from the skeleton units, this unit and NXGLUE_APP_OBJS / NXGLUE_APP_USE (the other units'
#   objects and NXGLUE_USE words).
#   NXGLUE_PKG_LIFTER / NXGLUE_PKG_GAMELIB_SRC / NXGLUE_PKG_FILES   (mk/nxglue.mk unit-stage; derived when unset, below)
# Gives: unit (the default), app-link, gen (glgen over guestlifter.profile), gamelib (the game code library from $(GEN)),
#   test (check-names + dup-deny), check-names, unit-stage (one unit of the app package, PKG_UNIT: + the game-code kit and
#   builder/), guestlifter-gamebuild-kit (the kit alone), sdk-guard (on the app link), clean.
# The skeleton units (the bundle's src/port/, compiled here with the port's flags): guestlifter_rt.c (the lifter runtime's
#   one implementing file), movie.c (only with NXGLUE_USE sys-host-movie), gamelib_entry.c (the game code library's entry,
#   -DGAMELIB_ENTRY=<name>_game_tables; with guestlifter.profile hle_keep also the kept bodies' slots, from the generated
#   $(B)/port/nxglue_port_keep.h). A port file of the same name (runtime/guestlifter_rt.c, runtime/movie.c,
#   tools/gamelib_entry.c) replaces the bundle's.
# Generated: $(B)/port/rt_port.h, which core/rt compat rt.h includes: NXRT_COMPAT_ENV_NAMED (the entry's knob lookup),
#   <MODULE>_BASE per module, the GAME_* tags, NXGLUE_PORT_GAMELIB_NAME / _ENTRY (the strings .rt.gamelib_name / _entry
#   name). A port file runtime/rt_port.h replaces it. The plat_* names (was runtime/platform.h) are core/rt compat
#   nxglue_platform_names.h; ct_env (was runtime/ct_env.h) is guest-lifter hooks.h + the entry's weak definition.
NXGLUE_PORT_MK_FILE := $(abspath $(lastword $(MAKEFILE_LIST)))
NXGLUE_PORT_MK_DIR := $(dir $(NXGLUE_PORT_MK_FILE))
ifneq ($(shell uname -s),Linux)
$(error nxglue-port.mk: the port skeleton builds on Linux; Windows / macOS come with the library's packaging, not a port copy)
endif
# the unit's values: nxglue.profile [unit] rows (key = value; whole-line # comments; a command-line value wins, for tests)
$(if $(wildcard nxglue.profile),,$(error nxglue-port.mk: no nxglue.profile in $(CURDIR) (run in a port folder: make -C ports/<code> -f <bundle>/mk/nxglue-port.mk)))
nxglue_unit_row = $(shell awk -v k='$(1)' '/^[ \t]*\[/ { s = $$0; gsub(/[ \t\[\]]/, "", s); next } s == "unit" && index($$0, "=") { kk = substr($$0, 1, index($$0, "=") - 1); gsub(/[ \t]/, "", kk); if (kk == k) { v = substr($$0, index($$0, "=") + 1); gsub(/^[ \t]+|[ \t]+$$/, "", v); print v; exit } }' nxglue.profile)
NXGLUE_UNIT_ROWS := NAME:name GAME:game USE:use EXTRA_BASES:extra_bases
$(foreach r,$(NXGLUE_UNIT_ROWS),$(if $(filter undefined,$(origin NXGLUE_PORT_$(firstword $(subst :, ,$(r))))),$(eval NXGLUE_PORT_$(firstword $(subst :, ,$(r))) := $(call nxglue_unit_row,$(lastword $(subst :, ,$(r)))))))
$(foreach r,NAME:name GAME:game,$(if $(strip $(NXGLUE_PORT_$(firstword $(subst :, ,$(r))))),,$(error nxglue-port.mk: $(CURDIR)/nxglue.profile has no [unit] $(lastword $(subst :, ,$(r))) row (see the head of mk/nxglue-port.mk))))
HOSTARCH := $(patsubst arm64,aarch64,$(shell uname -m))
ARCH     ?= $(HOSTARCH)
# (default: the bundle this file is in)
NXGLUE_SDK ?= $(abspath $(NXGLUE_PORT_MK_DIR)..)
B        ?= build/$(ARCH)
GEN      ?= generated
comma    := ,
EXE       = $(B)/nxglue$(NXGLUE_EXE_SUFFIX)
DEPS     ?=
DEPINC   := $(if $(DEPS),-I$(DEPS)/include)
NXGLUE_USE := port $(NXGLUE_PORT_USE) $(NXGLUE_APP_USE)
# the unit code (--port <code>): a port in the monorepo's ports/ folder (ports/<code>/, beside ports/ship.tsv) is its folder
# name (ports-in-monorepo U2: the folder name may differ from the code name); elsewhere the code name
NXGLUE_PORT_CODE ?= $(if $(wildcard $(CURDIR)/../ship.tsv),$(notdir $(CURDIR)),$(NXGLUE_PORT_NAME))
NXGLUE_UNIT_ID := $(subst -,_,$(NXGLUE_PORT_CODE))
NXGLUE_VALUES_SYM := nxglue_values_tsv_$(NXGLUE_UNIT_ID)
NXGLUE_HOOKS_SYM := nxglue_hooks_tsv_$(NXGLUE_UNIT_ID)
NXGLUE_WARPS_SYM := nxglue_warps_tsv_$(NXGLUE_UNIT_ID)
GUESTLIFTER_GEN = $(GEN)
# (unit-stage values the port gave, read before mk/nxglue.mk sets its defaults)
NXGLUE_PORT_PKG_LIFTER_GIVEN := $(NXGLUE_PKG_LIFTER)
NXGLUE_PORT_PKG_SRC_GIVEN    := $(NXGLUE_PKG_GAMELIB_SRC)
.DEFAULT_GOAL := unit
# the game-code kit (guest-lifter mk/gamebuild.mk: the setup page's build on a player's machine) compiles what `make` does:
# the skeleton's (or the port's) entry with its entry flags, linked with GAMELIB_SHARED (set below; recursive: read late)
GAMEBUILD_ENTRY   ?= $(NXGLUE_PORT_ENTRY_SRC)
GAMEBUILD_CFLAGS  ?= $(strip $(filter-out -I% -ffile-prefix-map=% -fdebug-prefix-map=% -fmacro-prefix-map=%,$(NXGLUE_PORT_ENTRY_FLAGS)))
GAMEBUILD_INCLUDE ?= $(patsubst -I%,%,$(filter -I%,$(NXGLUE_PORT_ENTRY_FLAGS)))
include $(NXGLUE_PORT_MK_DIR)nxglue.mk
NXGLUE_PORT_A32 := $(filter a32,$(GUESTLIFTER_GUEST_ARCH))

# ---- the units: the port's own + the skeleton's (a port file of the same name replaces a skeleton unit)
NXGLUE_PORT_SKEL_DIR := $(NXGLUE_SDK)/src/port
NXGLUE_PORT_SRCS ?= $(wildcard runtime/*.c)
NXGLUE_PORT_MAIN ?= runtime/port.c
NXGLUE_PORT_SKEL := guestlifter_rt.c $(if $(filter sys-host-movie,$(NXGLUE_USE)),movie.c)
NXGLUE_PORT_SKEL := $(foreach f,$(NXGLUE_PORT_SKEL),$(if $(filter %/$(f),$(NXGLUE_PORT_SRCS)),,$(f)))
UNIT_OBJ := $(patsubst %.c,$(B)/rt/%.o,$(NXGLUE_PORT_SRCS))
RT_OBJ  := $(UNIT_OBJ) $(patsubst %.c,$(B)/rt/skel/%.o,$(NXGLUE_PORT_SKEL))
RTFLAGS := $(NXGLUE_GUARD_CFLAGS) -O2 -g -fno-strict-aliasing -Wall -Wno-unused-function -Wno-format \
           $(NXGLUE_RT_INC) $(NXGLUE_INC_port) -Iruntime -I$(B)/port $(GUESTLIFTER_CFLAGS) \
           $(GUESTLIFTER_RT_CFLAGS) $(GUESTLIFTER_A32_CFLAGS) $(NXGLUE_INC_gfx-host) $(NXGLUE_INC_sys-host) \
           -I$(NXGLUE_INCDIR)/rt-bridge -I$(NXGLUE_INCDIR)/audio-host $(DEPINC) $(NXGLUE_PORT_CFLAGS)
ifeq ($(findstring -windows-,$(NXGLUE_ZTARGET)),)
NXGLUE_EXE_SUFFIX :=
LDFLAGS := -fuse-ld=lld -rdynamic $(if $(DEPS),-L$(DEPS)/lib -Wl$(comma)-rpath-link$(comma)$(DEPS)/lib) -lSDL3 -lavformat -lavcodec -lavutil -lswscale \
           -lvulkan -lshaderc_shared -lpthread -ldl -lm $(NXGLUE_PORT_LDLIBS)
else
# Windows (plan windows-android W4): nxglue.exe, the import libraries of tools/ci/build-deps.sh --windows (DEPS), the system
# Vulkan loader (vulkan-1.dll), bcrypt (sys-host plat/random.c), the app manifest (src/port/windows/nxglue.rc: UTF-8 code
# page, long paths, Windows 10 1903+; plan D8) and a 256 MB main-thread stack reserve (plan 2.2). No -rdynamic: the game
# library's link to the app's functions is the export-list model (proposal winand-p4, not landed): until it lands a Windows
# game library cannot bind the app (no game runs; the game list and --version do).
NXGLUE_EXE_SUFFIX := .exe
NXGLUE_WIN_RC := $(NXGLUE_SDK)/src/port/windows/nxglue.rc
LDFLAGS := -fuse-ld=lld $(if $(DEPS),-L$(DEPS)/lib) -lSDL3 -lavformat -lavcodec -lavutil -lswscale -lvulkan-1 -lshaderc_shared \
           -lbcrypt -lws2_32 -lole32 -lshell32 -luuid -Wl,--stack$(comma)268435456 $(NXGLUE_WIN_RC) $(NXGLUE_PORT_LDLIBS)
endif

# ---- the game code library (made by `make gen` from the user's own game files; never committed): $(B)/<name>_game.so
# next to the app, with its id file <name>_game.so.id (core/rt CONTRACTS section 4: the app loads only a library with its
# own id). Generated code: the SDK toolchain (zig cc, gnu23), the lifter's CPU floor flags (guestlifter.mk), -O1.
NXGLUE_PORT_GAMELIB_NAME  := $(NXGLUE_PORT_NAME)_game.so
NXGLUE_PORT_GAMELIB_ENTRY := $(NXGLUE_PORT_NAME)_game_tables
GENOPT   ?= -O1
GENARCH  ?= $(if $(filter x86_64,$(ARCH)),$(GUESTLIFTER_FLOOR_CFLAGS_X86),$(GUESTLIFTER_FLOOR_CFLAGS_A64))
GENFLAGS := $(NXGLUE_GEN_CSTD) $(GENOPT) $(GENARCH) -fPIC -fno-strict-aliasing -Wno-return-type -Wno-unused-label \
            -fvisibility=hidden -Iruntime -I$(B)/port $(GUESTLIFTER_CFLAGS) $(NXGLUE_RT_INC) $(DEPINC)
# the modules in load order: main, the profile's others, sdk (those with generated code)
GEN_MODS := $(foreach m,main $(filter-out main sdk,$(GUESTLIFTER_MODULES)) sdk,$(if $(wildcard $(GEN)/$(m)/*.c),$(m)))
GEN_SRC  := $(foreach m,$(GEN_MODS),$(wildcard $(GEN)/$(m)/*.c))
NXGLUE_PORT_ENTRY_SRC := $(or $(wildcard tools/gamelib_entry.c),$(NXGLUE_PORT_SKEL_DIR)/gamelib_entry.c)
NXGLUE_PORT_ENTRY_OBJ := $(B)/obj/port/gamelib_entry.o
GEN_OBJ  := $(patsubst $(GEN)/%.c,$(B)/obj/%.o,$(GEN_SRC)) $(NXGLUE_PORT_ENTRY_OBJ)
GAMELIB  := $(B)/$(NXGLUE_PORT_GAMELIB_NAME)
GAMELIB_SHARED := -shared -fuse-ld=lld -Wl,--build-id=sha1   # (the id run-ident names the library by; make's zig-cc adds it itself, gamebuild's zig does not)
# the entry's flags (make and the kit's gamebuild alike; A32: gamelib.h includes the lifter's cpu32_state.h, which the a32
# generated-code flags do not put on the path). gamebuild has one cflags line for every unit: the -D words reach the
# generated units too (a name macro; for A32 also GUESTLIFTER_A32=1)
NXGLUE_PORT_ENTRY_FLAGS = $(GENFLAGS) $(if $(NXGLUE_PORT_A32),$(GUESTLIFTER_RT_CFLAGS) $(GUESTLIFTER_A32_CFLAGS)) -DGAMELIB_ENTRY=$(NXGLUE_PORT_GAMELIB_ENTRY) \
                          $(if $(GL_HLE_KEEP),-DNXGLUE_PORT_KEEP=1)
# GAMELIB_ID: what the library is built from (the bundle's generator sources and CPU headers, the profile and patch table:
# GUESTLIFTER_GAMELIB_SRCS; the entry, the HLE list, the flags, the generator's rules); another id is never loaded.
# Repo and bundle inputs only (ports-in-monorepo 9.5, 12-08): never a file `make gen` writes from the dump ($(GEN)/*/cold.txt,
# preempt.txt, regs.txt were hashed until 12-08) and never a path (-I and the -f*-prefix-map flags are left out; the
# generator's own input files are hashed by content, not by their absolute path), so the gate, a developer tree and the
# release build of one commit carry one id. The generator's rules = the arguments `make gen` passes (GL_GENARGS without
# --jobs and without its file paths) + the coldmode.
GAMELIB_RULEFILES := $(abspath $(GENCOLD_KEEP) $(FP_EXACT_LIST))
GAMELIB_RULES  := $(filter-out $(GAMELIB_RULEFILES),$(subst --jobs $(GUESTLIFTER_JOBS),,$(strip $(GL_GENARGS)))) coldmode=$(GUESTLIFTER_COLDMODE)
GAMELIB_HASHED := $(NXGLUE_PORT_ENTRY_SRC) $(wildcard $(GL_HLE) $(GL_HLE_KEEP)) guestlifter.profile $(wildcard $(GAMELIB_RULEFILES))
GAMELIB_ID := $(shell (cat $(GAMELIB_HASHED) $(GUESTLIFTER_GAMELIB_SRCS); \
              echo '$(filter-out -I% -ffile-prefix-map=% -fdebug-prefix-map=% -fmacro-prefix-map=%,$(GENFLAGS)) $(NXGLUE_PORT_GAMELIB_ENTRY)'; \
              echo '$(GAMELIB_RULES)') | sha256sum | cut -c1-16)
GAMELIB_STAMP := $(B)/gamelib-id.txt
$(shell mkdir -p $(B)/port && [ "`cat $(GAMELIB_STAMP) 2>/dev/null`" = "$(GAMELIB_ID)" ] || echo $(GAMELIB_ID) > $(GAMELIB_STAMP))
# the app objects rebuild when the SDK bundle changes (its headers move with the bundle folder: -MP leaves the old paths as
# empty targets, which never make an object out of date)
SDK_STAMP := $(B)/sdk-bundle.txt
$(shell [ "`cat $(SDK_STAMP) 2>/dev/null`" = "$(NXGLUE_SDK)" ] || echo $(NXGLUE_SDK) > $(SDK_STAMP))

# ---- $(B)/port/rt_port.h (written when its text changes): the port's values for core/rt compat
NXGLUE_PORT_BASES ?= $(shell $(GL_PROF) modules | tr ' ' '@')
NXGLUE_PORT_BASES += $(NXGLUE_PORT_EXTRA_BASES)
NXGLUE_PORT_H  := \#
NXGLUE_PORT_SP := $() $()
define NXGLUE_PORT_NL


endef
NXGLUE_PORT_BASE_DEFS := $(subst $(NXGLUE_PORT_NL) ,$(NXGLUE_PORT_NL),$(foreach p,$(NXGLUE_PORT_BASES),$(NXGLUE_PORT_H)define $(shell echo '$(firstword $(subst @, ,$(p)))' | tr a-z A-Z)_BASE $(lastword $(subst @, ,$(p)))ull$(NXGLUE_PORT_NL)))
define NXGLUE_PORT_RTH_TEXT
// $(B)/port/rt_port.h: generated by mk/nxglue-port.mk (the port skeleton) from nxglue.profile [unit] and guestlifter.profile;
// do not edit (a port file runtime/rt_port.h replaces it). core/rt compat rt.h includes it at its end.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "nxglue_rt.h"
$(if $(NXGLUE_PORT_A32),#include "guest32.h"   // (A32: G2H and H2G over the 4 GB window at host address 0))
#define NXRT_COMPAT_ENV_NAMED nxglue_port_env_named   // (core/port: the library knob lookup)
$(NXGLUE_PORT_BASE_DEFS)
enum { GAME_OTHER, $(subst $(NXGLUE_PORT_SP),$(comma)$(NXGLUE_PORT_SP),$(strip $(addprefix GAME_,$(NXGLUE_PORT_GAME)))) };   // the build table's tags
#define NXGLUE_PORT_GAMELIB_NAME  "$(NXGLUE_PORT_GAMELIB_NAME)"    // .rt.gamelib_name
#define NXGLUE_PORT_GAMELIB_ENTRY "$(NXGLUE_PORT_GAMELIB_ENTRY)"   // .rt.gamelib_entry
endef
NXGLUE_PORT_RTH := $(B)/port/rt_port.h
ifneq ($(file < $(NXGLUE_PORT_RTH)),$(NXGLUE_PORT_RTH_TEXT))
$(file > $(NXGLUE_PORT_RTH),$(NXGLUE_PORT_RTH_TEXT))
endif

# ---- $(B)/port/nxglue_port_keep.h (written when its text changes; only with guestlifter.profile hle_keep, guest-lifter
# CONTRACTS r18): one NXRT_HOOK_KEEP(<symbol>) per name of the keep list (core/rt nxglue_rt_hooks.h: the slot a hook row by
# that symbol is installed into). The skeleton entry includes it under -DNXGLUE_PORT_KEEP; a port writes no entry for it.
# Every kept name must be in the hle list (glgen keeps only bound functions).
NXGLUE_PORT_NAMES = $(shell grep -v '^$(NXGLUE_PORT_H)' $(1) | tr -d ' \t\r' | grep -v '^$$')
ifneq ($(GL_HLE_KEEP),)
$(if $(wildcard $(GL_HLE_KEEP)),,$(error nxglue-port.mk: guestlifter.profile hle_keep = $(GL_HLE_KEEP): no such file))
NXGLUE_PORT_KEEP_NAMES := $(call NXGLUE_PORT_NAMES,$(GL_HLE_KEEP))
NXGLUE_PORT_KEEP_STRAY := $(filter-out $(call NXGLUE_PORT_NAMES,$(GL_HLE)),$(NXGLUE_PORT_KEEP_NAMES))
$(if $(NXGLUE_PORT_KEEP_STRAY),$(error nxglue-port.mk: hle_keep names $(NXGLUE_PORT_KEEP_STRAY), not in the hle list $(GL_HLE)))
define NXGLUE_PORT_KEEP_TEXT
// $(B)/port/nxglue_port_keep.h: generated by mk/nxglue-port.mk (the port skeleton) from guestlifter.profile hle_keep; do not
// edit. One kept body's slot per line (core/rt nxglue_rt_hooks.h NXRT_HOOK_KEEP); the skeleton entry includes it.
#pragma once
$(subst $(NXGLUE_PORT_NL) ,$(NXGLUE_PORT_NL),$(foreach s,$(NXGLUE_PORT_KEEP_NAMES),NXRT_HOOK_KEEP($(s))$(NXGLUE_PORT_NL)))
endef
NXGLUE_PORT_KEEP_H := $(B)/port/nxglue_port_keep.h
ifneq ($(file < $(NXGLUE_PORT_KEEP_H)),$(NXGLUE_PORT_KEEP_TEXT))
$(file > $(NXGLUE_PORT_KEEP_H),$(NXGLUE_PORT_KEEP_TEXT))
endif
endif

# the game code library alone (gates, benches: next to the app it is tested with); needs `make gen` first
gamelib: check-names
	@[ -n "$(strip $(GEN_SRC))" ] || { echo "nxglue-port.mk gamelib: no generated code in $(GEN) (make gen first, with the player's own exefs)"; exit 1; }
	@$(MAKE) --no-print-directory -f $(NXGLUE_PORT_MK_FILE) $(GAMELIB)   # (-f: a port has no Makefile of its own)

# the unit's profile in its build folder (unit.txt names it; tools/ports/app.sh puts it in share/nxglue/ports/<code>/)
$(B)/nxglue.profile: nxglue.profile
	@mkdir -p $(dir $@)
	cp nxglue.profile $@.tmp && mv -f $@.tmp $@

$(RT_OBJ): $(SDK_STAMP) $(NXGLUE_PORT_RTH) $(wildcard runtime/*.h)
$(B)/rt/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(RTFLAGS) -c $< -o $@
$(B)/rt/skel/%.o: $(NXGLUE_PORT_SKEL_DIR)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(RTFLAGS) -c $< -o $@
# the lifter runtime's implementing file is guest-kind neutral (guest-lifter r21, owner 12-13): one object serves every unit
# of an app, A64 and A32; an A32 port's GUESTLIFTER_A32_CFLAGS never reach it
$(B)/rt/skel/guestlifter_rt.o: RTFLAGS := $(filter-out $(GUESTLIFTER_A32_CFLAGS),$(RTFLAGS))
# the app names the library and its id (.rt.gamelib_*)
$(patsubst %.c,$(B)/rt/%.o,$(NXGLUE_PORT_MAIN)): $(GAMELIB_STAMP)
$(patsubst %.c,$(B)/rt/%.o,$(NXGLUE_PORT_MAIN)): RTFLAGS += -DGAMELIB_ID='"$(GAMELIB_ID)"'
# the port unit: its own files name their sections after the unit; the entry carries the profile's module_alias pairs
# (an alias has no game code; guest-lifter r17 gl_module_alias_set)
$(UNIT_OBJ): RTFLAGS += -DNXGLUE_UNIT=$(NXGLUE_UNIT_ID)
$(patsubst %.c,$(B)/rt/%.o,$(NXGLUE_PORT_MAIN)): RTFLAGS += -DNXGLUE_UNIT_MODULE_ALIASES='"$(GUESTLIFTER_ALIAS_PAIRS)"'
$(UNIT_OBJ): $(B)/unit-flags.txt

$(B)/obj/%.o: $(GEN)/%.c $(GAMELIB_STAMP)
	@mkdir -p $(dir $@)
	@$(CC) $(GENFLAGS) -c $< -o $@
$(NXGLUE_PORT_ENTRY_OBJ): $(NXGLUE_PORT_ENTRY_SRC) $(GAMELIB_STAMP) $(NXGLUE_PORT_RTH) $(NXGLUE_PORT_KEEP_H)
	@mkdir -p $(dir $@)
	$(CC) $(NXGLUE_PORT_ENTRY_FLAGS) -DGAMELIB_ID='"$(GAMELIB_ID)"' \
	  -DGAMELIB_MODULES='$(foreach m,$(GEN_MODS),X($(m)))' -c $< -o $@
# the runtime functions it calls are the app's own (-rdynamic, resolved when the app loads it); linked to a temp file, then renamed over
$(GAMELIB): $(GEN_OBJ)
	$(CC) $(GAMELIB_SHARED) -o $@.tmp $^
	mv -f $@.tmp $@
	echo $(GAMELIB_ID) > $@.id

# the app executable (app-link: tools/ports/app.sh only): linked to a temp file, then renamed over (never write over a running binary)
# runtime/values.tsv (the game values table, NxgluePort.values): its object (mk/nxglue.mk) is linked when the file exists
# and runtime/hooks.tsv (the hook rows, NxgluePort.hook_table) and runtime/warps.tsv (the level select,
# NxgluePort.warp_levels) the same way
NXGLUE_PORT_VALUES_OBJ := $(if $(wildcard $(NXGLUE_VALUES_TSV)),$(NXGLUE_VALUES_OBJ)) $(if $(wildcard $(NXGLUE_HOOKS_TSV)),$(NXGLUE_HOOKS_OBJ)) \
  $(if $(wildcard $(NXGLUE_WARPS_TSV)),$(NXGLUE_WARPS_OBJ))
app-link: check-names $(EXE)
$(EXE): $(RT_OBJ) $(NXGLUE_PORT_VALUES_OBJ) $(NXGLUE_APP_OBJS) $(NXGLUE_LIB_FILES)
	@mkdir -p $(dir $@)link
	$(CXX) -o $(dir $@)link/$(notdir $@) $(RT_OBJ) $(NXGLUE_PORT_VALUES_OBJ) $(NXGLUE_APP_OBJS) $(NXGLUE_LIBS) -L$(NXGLUE_LIBDIR) $(NXGLUE_GUARD_LDFLAGS) $(LDFLAGS)
	mv -f $(dir $@)link/$(notdir $@) $@

# ---- the unit alone (tools/ports/app.sh): its objects and values object, and $(B)/unit.txt: the objects, the NXGLUE_USE
# words, the extra link libraries, the guest kind and the lifter runtime's flags key (one runtime object serves every unit
# of an app: the keys must match)
NXGLUE_UNIT_RTKEY := $(shell echo '$(filter-out -I% -ffile-prefix-map=% -fdebug-prefix-map=% -fmacro-prefix-map=%,$(GUESTLIFTER_CFLAGS) $(GUESTLIFTER_RT_CFLAGS))' | sha256sum | cut -c1-16)
NXGLUE_UNIT_FLAGS := $(NXGLUE_UNIT_ID) $(GUESTLIFTER_ALIAS_PAIRS)
ifneq ($(file < $(B)/unit-flags.txt),$(NXGLUE_UNIT_FLAGS))
$(shell mkdir -p $(B))
$(file > $(B)/unit-flags.txt,$(NXGLUE_UNIT_FLAGS))
endif
unit: check-names $(UNIT_OBJ) $(NXGLUE_PORT_VALUES_OBJ) $(B)/nxglue.profile
	@{ echo "code $(NXGLUE_UNIT_ID)"; echo "objs $(abspath $(UNIT_OBJ) $(NXGLUE_PORT_VALUES_OBJ))"; \
	   echo "use $(filter-out port,$(NXGLUE_USE))"; echo "ldlibs $(NXGLUE_PORT_LDLIBS)"; \
	   echo "guest $(if $(NXGLUE_PORT_A32),a32,a64)"; echo "rtkey $(NXGLUE_UNIT_RTKEY)"; } > $(B)/unit.txt.tmp
	@mv -f $(B)/unit.txt.tmp $(B)/unit.txt
	@echo "unit $(NXGLUE_PORT_NAME): $(B)/unit.txt"

# the lifter: the bundle's glgen over guestlifter.profile (needs the user's own exefs; never committed)
gen: guestlifter-check guestlifter-gen

# The library-move checks (dup_check, the bundle's tool): a copy listed in .nxglue-deleted.tsv may not come back.
test: check-names dup-deny
dup-deny:
	@if [ -f $(NXGLUE_SDK_HOST)/tools/dup_check.py ]; then python3 -I $(NXGLUE_SDK_HOST)/tools/dup_check.py --deny-only .; \
	else echo "dup-deny: SKIP (no tools/dup_check.py in the SDK bundle $(NXGLUE_SDK_HOST))"; fi

# Owner 12-07 (no bridge in ports): only the new library names (gfx-host / sys-host). A pre-rename library name in the
# port's own files fails the build. Not scanned: build outputs, the game files, .nxglue-deleted.tsv (history of deleted
# copies) and gate-ports.tsv.row (its smoke-mode column is nxglue-ops' vocabulary). Outside git: skipped.
NXGLUE_PORT_OLD_NAMES_RE := nvn[h]ost|hos[h]ost|NVN[H]OST|HOS[H]OST|nvn[-]host|hos[-]host|Nvn[h]ost|Hos[h]ost
check-names:
	@if ! git rev-parse --is-inside-work-tree > /dev/null 2>&1; then echo "check-names: SKIP (not a git tree)"; \
	elif git grep -nE '$(NXGLUE_PORT_OLD_NAMES_RE)' -- . ':!.nxglue-deleted.tsv' ':!gate-ports.tsv.row' ':!build' ':!extracted' ':!generated*'; then \
	  echo "check-names: FAIL (old library names above; use the gfx-host / sys-host names)"; exit 1; else echo "check-names: ok"; fi

# One unit of the app package (make unit-stage PKG_UNIT PKG_EXE PKG_DIR NXGLUE_SDK [PKG_DEPS] [PKG_ZIG]: tools/ports/app.sh
# APP_STAGE only): mk/nxglue.mk nxglue-unit-stage with the unit's launcher from nxglue.profile [launcher]. The setup page's game code build gets the entry
# (the skeleton's or the port's) and the port's HLE list (a lib: list is the bundle's, staged by the lifter step);
# the lifter headers follow the profile's arch.
NXGLUE_PKG_LIFTER      := $(or $(NXGLUE_PORT_PKG_LIFTER_GIVEN),$(if $(NXGLUE_PORT_A32),a32,a64))
NXGLUE_PKG_GAMELIB_SRC := $(strip $(or $(NXGLUE_PORT_PKG_SRC_GIVEN),$(NXGLUE_PORT_ENTRY_SRC) $(filter-out /%,$(wildcard $(GL_HLE) $(GL_HLE_KEEP)))))
# The setup page's game code phase (core/binders/nxglue_setup.h) runs <exe dir>/builder/bin/gamebuild --profile <exe dir>/
# gamebuild.profile: the package gets the kit (gamebuild.profile + gamebuild-src/, written fresh into $(B)/pkg-kit for
# this ARCH and bundle: its id is the exe's GAMELIB_ID, nxglue-stage.sh refuses another) and builder/ (PKG_BUILDER, a `make
# builder` folder; else nxglue-stage.sh puts it together from the bundle's gamebuild, sdkbind, glgen, cpumap.tsv + PKG_ZIG).
# PKG_ZIG defaults to the deps zig of this ARCH when that folder exists (~/nxglue-deps/zig/<version>/<ARCH>-linux).
NXGLUE_PKG_KIT := $(B)/pkg-kit/gamebuild.profile
PKG_ZIG ?= $(patsubst %/zig,%,$(wildcard $(HOME)/nxglue-deps/zig/$(NXGLUE_ZIG_VERSION)/$(ARCH)-linux/zig))
nxglue-unit-stage: nxglue-pkg-kit
nxglue-pkg-kit:
	rm -rf $(dir $(NXGLUE_PKG_KIT))
	$(MAKE) --no-print-directory -f $(NXGLUE_PORT_MK_FILE) guestlifter-gamebuild-kit GAMEBUILD_PROFILE_OUT=$(NXGLUE_PKG_KIT)
# (the kit's include folders: $(B)/port/rt_port.h is written when make reads this file; named so a missing one stops here)
guestlifter-gamebuild-kit: $(NXGLUE_PORT_RTH)
unit-stage: nxglue-unit-stage

# print a skeleton value (tests, gates): make nxglue-port-print V=<variable>
nxglue-port-print:
	@echo '$($(V))'

# guard layers 2 + 4 (nxglue SDK): every input of this unit's objects (its own and the skeleton's, compiled here) came from
# this port folder, the bundle, DEPS or the system (tools/ports/app.sh runs it for every unit: make unit sdk-guard)
sdk-guard: $(RT_OBJ) $(NXGLUE_PORT_VALUES_OBJ)
clean:
	rm -rf build
.PHONY: gen gamelib test dup-deny check-names clean unit-stage nxglue-port-print unit app-link nxglue-pkg-kit
