# nxglue port entry (core/port). SPDX-License-Identifier: MIT
#   make             build/libnxglue_port.a (static; the headers of core, core/rt + its bridge, sys-host, gfx-host, the config/ settings
#                    aggregator, audio-host, input-host (+ its profiles), the core binders and SDL3; links them in the port, CONTRACTS core/port 0)
#   make test        G0: the unit tests (no window, no GPU, no game: args, derived facts, rtld order, struct checks, the
#                    quit order on nxglue core's fake event source), abi-check, the a64 instantiation header against
#                    guest-lifter's headers (compile-only)
#   make abi-update  rewrite tests/abi/layout_lp64.txt after a deliberate layout change (NXGLUE_ABI on a real break)
# The module include dirs default to this monorepo's; a port's source build passes its own (NXGLUE_DIR paths).
# cc / ar unless the caller names them (shared/toolchain.mk, included below, then keeps them: it only gives t_port_lists
# the link driver of the module archives)
ifneq ($(filter default undefined,$(origin CC)),)
CC := cc
endif
ifneq ($(filter default undefined,$(origin AR)),)
AR := ar
endif
CFLAGS ?= -O2 -g
B ?= build
SDL3_PREFIX ?= $(HOME)/nxglue-deps/x86_64
TOP := ../..
# settings_desc.h: the one copy (CONTRACTS.md 5)
SETDESC_INC ?= $(TOP)/shared/settings
SYSHOST_INC ?= $(TOP)/modules/sys-host/include
GFXHOST_INC ?= $(TOP)/modules/gfx-host/include
# the settings aggregator (cfg_*, libnxglue_port_config.a): config/ here (lib-rename S2L F8 part 2; was modules/gfx-host/port/config)
PORT_CONFIG_DIR ?= config
AUDIOHOST_INC ?= $(TOP)/modules/audio-host/include
INPUTHOST_INC ?= $(TOP)/modules/input-host/include
INPUTHOST_PROFILES ?= $(TOP)/modules/input-host/profiles
GL ?= $(TOP)/modules/guest-lifter
GLCC ?= clang
WFLAGS := -std=c11 -Wall -Wextra -Werror
INC := -Iinclude -I$(SETDESC_INC) -I../../shared/plat -Isrc -I../include -I../binders -I../rt/include -I../rt/bridge -I$(SYSHOST_INC) -I$(GFXHOST_INC) \
       -I$(PORT_CONFIG_DIR) -I$(AUDIOHOST_INC) -I$(INPUTHOST_INC) -I$(INPUTHOST_PROFILES) -I$(SDL3_PREFIX)/include
SRC := src/args.c src/derive.c src/state.c src/port.c src/defaults.c src/defaults_nvnset.c src/defaults_rt.c src/services.c src/hooktable.c src/wide.c src/values.c src/app.c src/app_main.c src/games.c src/games_ui.c src/buttons.c
OBJ := $(patsubst src/%.c,$(B)/obj/%.o,$(SRC))
HDR := $(wildcard include/*.h) src/port_int.h
TESTS := t_port_args t_port_derive t_port_quit t_port_defaults t_port_log t_port_aapcs32 t_port_table t_port_rt_defaults t_port_values t_port_lists t_port_units t_port_buttons t_port_wide
# the tests link nxglue core and core/rt (built here, in $(B)), SDL3 for the core
CORE_A := $(B)/core/libnxglue.a
RT_A := $(B)/rt/libnxglue_rt.a
TLD := -L$(SDL3_PREFIX)/lib -lSDL3 -Wl,-rpath,$(SDL3_PREFIX)/lib -lpthread -ldl

all: lib
lib: $(B)/libnxglue_port.a
$(B)/obj/%.o: src/%.c $(HDR)
	@mkdir -p $(dir $@)
	$(CC) $(WFLAGS) $(CFLAGS) -fPIC -D_GNU_SOURCE $(INC) -c $< -o $@
$(B)/libnxglue_port.a: $(OBJ)
	rm -f $@ && $(AR) rcs $@ $(OBJ)
$(CORE_A):
	$(MAKE) -C .. B=$(abspath $(B))/core CC="$(CC)" AR="$(AR)" SDL3_PREFIX=$(SDL3_PREFIX) $(abspath $(CORE_A))
$(RT_A):
	$(MAKE) -C ../rt B=$(abspath $(B))/rt CC="$(CC)" AR="$(AR)" SDL3_PREFIX=$(SDL3_PREFIX) $(abspath $(RT_A))
$(B)/tests/%: tests/%.c ../tests/th.h ../tests/tu.h $(HDR) $(B)/libnxglue_port.a $(CORE_A) $(RT_A)
	@mkdir -p $(dir $@)
	$(CC) -std=c11 -Wall -Wextra -Werror $(CFLAGS) -D_GNU_SOURCE $(INC) -I../tests $< $(B)/libnxglue_port.a $(CORE_A) $(RT_A) $(TLD) -o $@
# t_port_rt_defaults: src/defaults_rt.c (mods, nxmod, movie input) on core/rt's real bridge mods list and movie input,
# with fakes of sys-host, nxmod, gfx-host and input-host (no archive: the object alone)
$(B)/tests/t_port_rt_defaults: tests/t_port_rt_defaults.c tests/tp.h ../tests/th.h $(HDR) $(B)/obj/defaults_rt.o ../rt/bridge/mods.c ../rt/bridge/movie_input.c $(RT_A)
	@mkdir -p $(dir $@)
	$(CC) -std=c11 -Wall -Wextra -Werror $(CFLAGS) -D_GNU_SOURCE $(INC) -I../tests $< $(B)/obj/defaults_rt.o ../rt/bridge/mods.c \
	  ../rt/bridge/movie_input.c $(RT_A) $(TLD) -o $@
# t_port_buttons: src/buttons.c (button prompts follow the pad: nxglue_buttons_push at start and after the four input-host events)
# over fakes of input-host and sys-host (the object alone)
$(B)/tests/t_port_buttons: tests/t_port_buttons.c ../tests/th.h $(HDR) $(B)/obj/buttons.o
	@mkdir -p $(dir $@)
	$(CC) -std=c11 -Wall -Wextra -Werror $(CFLAGS) -D_GNU_SOURCE $(INC) -I../tests $< $(B)/obj/buttons.o $(TLD) -o $@
# t_port_wide: src/wide.c (the window shape helpers) over a fake gfx-host camera aspect and present count (the object alone)
$(B)/tests/t_port_wide: tests/t_port_wide.c ../tests/th.h $(HDR) $(B)/obj/wide.o
	@mkdir -p $(dir $@)
	$(CC) -std=c11 -Wall -Wextra -Werror $(CFLAGS) -D_GNU_SOURCE $(INC) -I../tests $< $(B)/obj/wide.o $(TLD) -lm -o $@
# t_port_values: NxgluePort.values over the aggregator and core/rt's cheats engine (config/config.c compiled in)
$(B)/tests/t_port_values: tests/t_port_values.c ../tests/th.h ../tests/tu.h $(HDR) $(B)/libnxglue_port.a $(CORE_A) $(RT_A) $(PORT_CONFIG_DIR)/config.c
	@mkdir -p $(dir $@)
	$(CC) -std=c11 -Wall -Wextra -Werror $(CFLAGS) -D_GNU_SOURCE $(INC) -I../tests $< $(PORT_CONFIG_DIR)/config.c $(B)/libnxglue_port.a $(CORE_A) $(RT_A) $(TLD) -o $@
# t_port_lists (settings-env-scope, owner 12-07): every library settings list the entry joins, in one aggregator
# (config/config.c compiled in), so a key or env suffix two libraries share fails here, not in a port. It links the
# module archives a port links (built here when missing, each with its own toolchain: the caller's CC is not passed on;
# gfx-host needs DEPS, as `make -C modules/gfx-host`).
DEPS ?= $(SDL3_PREFIX)
LISTS_ARCH := $(patsubst arm64,aarch64,$(shell uname -m))
GFXHOST_A ?= $(TOP)/modules/gfx-host/build/$(LISTS_ARCH)/libgfxhost.a
SYSHOST_A ?= $(TOP)/modules/sys-host/build/libsyshost.a
INPUTHOST_A ?= $(TOP)/modules/input-host/build/libinputhost.a
$(GFXHOST_A) $(SYSHOST_A) $(INPUTHOST_A): MAKEOVERRIDES :=
$(TOP)/modules/gfx-host/build/$(LISTS_ARCH)/libgfxhost.a:
	env -u CC -u CXX -u AR -u CFLAGS $(MAKE) -C $(TOP)/modules/gfx-host DEPS=$(DEPS) build/$(LISTS_ARCH)/libgfxhost.a
$(TOP)/modules/sys-host/build/libsyshost.a:
	env -u CC -u CXX -u AR -u CFLAGS $(MAKE) -C $(TOP)/modules/sys-host SDL3_PREFIX=$(SDL3_PREFIX) build/libsyshost.a
$(TOP)/modules/input-host/build/libinputhost.a:
	env -u CC -u CXX -u AR -u CFLAGS $(MAKE) -C $(TOP)/modules/input-host SDL3_PREFIX=$(SDL3_PREFIX) build/libinputhost.a
include $(TOP)/shared/toolchain.mk   # NXGLUE_CC / NXGLUE_CXX: the toolchain the module archives are built with (zig's libc++)
$(B)/tests/t_port_lists: tests/t_port_lists.c ../tests/th.h $(HDR) $(PORT_CONFIG_DIR)/config.c $(GFXHOST_A) $(SYSHOST_A) $(INPUTHOST_A)
	@mkdir -p $(dir $@) $(B)/obj/lists
	$(NXGLUE_CC) -std=c11 -Wall -Wextra -Werror $(CFLAGS) -D_GNU_SOURCE $(INC) -I../tests -c $< -o $(B)/obj/lists/t_port_lists.o
	$(NXGLUE_CC) -std=c11 -Wall -Wextra -Werror $(CFLAGS) -D_GNU_SOURCE $(INC) -c $(PORT_CONFIG_DIR)/config.c -o $(B)/obj/lists/config.o
	$(NXGLUE_CXX) $(B)/obj/lists/t_port_lists.o $(B)/obj/lists/config.o $(GFXHOST_A) $(SYSHOST_A) $(INPUTHOST_A) \
	  -L$(DEPS)/lib -lvulkan -lshaderc_shared -lm $(TLD) -o $@
# t_port_units (ports-in-monorepo U1): two fake units in one binary; core/rt/binders/tests/unit_rows.c once per unit (-DNXGLUE_UNIT=ua /
# ub, as the port skeleton compiles a unit) against core/rt compat + guest-lifter's headers: each unit's rows in its section
$(B)/tests/t_port_units: tests/t_port_units.c ../rt/binders/tests/unit_rows.c tests/tp.h ../tests/th.h $(HDR) ../rt/binders/compat/hle.h $(B)/libnxglue_port.a $(CORE_A) $(RT_A)
	@mkdir -p $(B)/obj/units $(dir $@)
	$(CC) -std=gnu11 -Wall -Wextra -Werror $(CFLAGS) -D_GNU_SOURCE $(GLINC) -DNXGLUE_UNIT=ua -c ../rt/binders/tests/unit_rows.c -o $(B)/obj/units/ua.o
	$(CC) -std=gnu11 -Wall -Wextra -Werror $(CFLAGS) -D_GNU_SOURCE $(GLINC) -DNXGLUE_UNIT=ub -DUNIT_ROWS_TWO=1 -c ../rt/binders/tests/unit_rows.c -o $(B)/obj/units/ub.o
	$(CC) -std=c11 -Wall -Wextra -Werror $(CFLAGS) -D_GNU_SOURCE $(INC) -I../tests $< $(B)/obj/units/ua.o $(B)/obj/units/ub.o \
	  $(B)/libnxglue_port.a $(CORE_A) $(RT_A) $(TLD) -o $@
# t_port_log: the one log policy (shared/logpolicy, header only; no library link)
$(B)/tests/t_port_log: tests/t_port_log.c ../tests/th.h $(TOP)/shared/logpolicy/nxglue_logpolicy.h $(TOP)/shared/envbool/nxglue_envbool.h
	@mkdir -p $(dir $@)
	$(CC) -std=c11 -Wall -Wextra -Werror $(CFLAGS) -D_GNU_SOURCE -I../tests -I$(TOP)/shared/logpolicy -I$(TOP)/shared/plat -I$(TOP)/shared/envbool \
	  -DNXGLUE_VERSION_FILE=\"$(abspath $(TOP)/VERSION)\" $< -o $@
# t_port_aapcs32: the A32 entry.s SDK-row argument widening (header only; no library link)
$(B)/tests/t_port_aapcs32: tests/t_port_aapcs32.c include/nxglue_port_aapcs32.h
	@mkdir -p $(dir $@)
	$(CC) -std=c11 -Wall -Wextra -Werror $(CFLAGS) -Iinclude -I$(SETDESC_INC) $< -o $@
test-unit: $(addprefix $(B)/tests/,$(TESTS))
	@rc=0; for t in $(TESTS); do SDL_VIDEO_DRIVER=dummy $(B)/tests/$$t || rc=1; done; exit $$rc
$(B)/abi/layout: tests/abi/layout.c $(HDR)
	@mkdir -p $(dir $@)
	$(CC) -std=c11 -Iinclude -I$(SETDESC_INC) -I../rt/include $< -o $@
abi-check: $(B)/abi/layout
	@$(B)/abi/layout | diff -u tests/abi/layout_lp64.txt - && echo "abi-check: ok (NXGLUE_ABI $$($(B)/abi/layout | sed -n 's/^NXGLUE_ABI //p'))"
	@echo '#include "nxglue_port.h"' | $(CC) -std=c11 -Wall -Wextra -Wpedantic -Werror -Iinclude -I$(SETDESC_INC) -I../rt/include -fsyntax-only -x c - && \
	  echo '#include "nxglue_port.h"' | c++ -std=c++17 -Wall -Wextra -Werror -Iinclude -I$(SETDESC_INC) -I../rt/include -fsyntax-only -x c++ - && \
	  echo "abi-check: nxglue_port.h compiles as C11 and C++17"
abi-update: $(B)/abi/layout
	$(B)/abi/layout > tests/abi/layout_lp64.txt
# The a64 and a32 instantiation headers against guest-lifter's headers and core/rt's compat layer (as a port compiles it;
# core/rt's stand-in port headers): compile-only, -Werror
GLINC := -I../../shared/plat -I../rt/bridge -I../rt/binders/tests/port -I../rt/binders/compat -I../rt/binders -I$(GL)/include/guestlifter -Iinclude -I$(SETDESC_INC) -I../rt/include -I$(SYSHOST_INC) -I$(GFXHOST_INC) -I$(INPUTHOST_INC) -I$(AUDIOHOST_INC)
# the lifter runtime's implementing file: guest-kind neutral (guest-lifter r21: GUESTLIFTER_RT_CFLAGS, never GUESTLIFTER_A32)
GLINCRT := -I../../shared/plat -I../rt/bridge -I../rt/binders/tests/port -I../rt/binders/compat -I../rt/binders -I$(GL)/include/guestlifter -I$(GL)/include/guestlifter/a32 -I$(GL)/include/guestlifter/rt/a32 -Iinclude -I$(SETDESC_INC) -I../rt/include -I$(SYSHOST_INC) -I$(GFXHOST_INC) -I$(INPUTHOST_INC) -I$(AUDIOHOST_INC)
GLINC32 := -DGUESTLIFTER_A32=1 -I../../shared/plat -I../rt/bridge -I../rt/binders/tests/port -I../rt/binders/compat -I../rt/binders -I$(GL)/include/guestlifter/a32 -I$(GL)/include/guestlifter -I$(GL)/include/guestlifter/rt/a32 -Iinclude -I$(SETDESC_INC) -I../rt/include -I$(SYSHOST_INC) -I$(GFXHOST_INC) -I$(INPUTHOST_INC) -I$(AUDIOHOST_INC)
binders-check:
	@$(GLCC) -std=gnu11 -Wall -Wextra -Werror -D_GNU_SOURCE $(GLINC) -fsyntax-only tests/compile_a64.c && \
	  $(GLCC) -std=gnu11 -Wall -Wextra -Werror -D_GNU_SOURCE $(GLINC32) -fsyntax-only tests/compile_a32.c && \
	  $(GLCC) -std=gnu11 -Wall -Wextra -Werror -D_GNU_SOURCE $(GLINC) -DNXGLUE_UNIT=cp -DNXGLUE_UNIT_MODULE_ALIASES='"sdk2=sdk"' -fsyntax-only tests/compile_a64.c && \
	  $(GLCC) -std=gnu11 -Wall -Wextra -Werror -D_GNU_SOURCE $(GLINC32) -DNXGLUE_UNIT=cp -fsyntax-only tests/compile_a32.c && \
	  echo "binders-check: ok (nxglue_port_a64.h and nxglue_port_a32.h against guest-lifter $$(cat $(GL)/VERSION 2>/dev/null), with and without a unit)"
# The port skeleton units (skeleton/: shape port-skeleton; the SDK bundle ships them as src/port/, mk/nxglue-port.mk
# compiles them in the port): each against core/rt compat + guest-lifter as a port compiles it, -Werror: guestlifter_rt.c once,
# guest-kind neutral (and refused with an A32 unit's flags), gamelib_entry.c a64 and a32
skeleton-check:
	@$(GLCC) -std=gnu11 -Wall -Wextra -Werror -Wno-format -D_GNU_SOURCE $(GLINCRT) -fsyntax-only skeleton/guestlifter_rt.c && \
	  ! $(GLCC) -std=gnu11 -D_GNU_SOURCE $(GLINCRT) $(GLINC32) -fsyntax-only skeleton/guestlifter_rt.c 2>/dev/null && \
	  for a in 64 32; do i="$(GLINC)"; [ $$a = 32 ] && i="$(GLINC32)"; \
	  $(GLCC) -std=gnu11 -Wall -Wextra -Werror -D_GNU_SOURCE $$i -DGAMELIB_ENTRY=t_game_tables -DGAMELIB_ID=\"t\" \
	    -DGAMELIB_MODULES="X(main) X(subsdk0) X(sdk)" -fsyntax-only skeleton/gamelib_entry.c || exit 1; done && \
	  $(GLCC) -std=gnu11 -Wall -Wextra -Werror -D_GNU_SOURCE $(GLINC) -fsyntax-only skeleton/movie.c && \
	  ! $(GLCC) -std=gnu11 -D_GNU_SOURCE $(GLINC) -fsyntax-only skeleton/gamelib_entry.c 2>/dev/null && \
	  echo "skeleton-check: ok (guestlifter_rt.c guest-kind neutral, refused with GUESTLIFTER_A32; gamelib_entry.c a64 + a32, movie.c; no GAMELIB_ENTRY: refused)"
# One app holds A64 and A32 units (owner 12-13, guest-lifter r21): the neutral runtime object, an A64 unit's and an A32 unit's
# instantiation (nxglue_port_a64.h / _a32.h) linked into one relocatable object: a duplicate strong symbol fails the link; and
# the weak definitions both kinds' binders make (the link keeps one) are only the names in tests/mix_weak.txt, whose bodies
# are the same function (CONTRACTS core/port 2.4)
mix-check:
	@mkdir -p $(B)/mix && \
	  $(GLCC) -std=gnu11 -O1 -Wno-format -D_GNU_SOURCE $(GLINCRT) -c skeleton/guestlifter_rt.c -o $(B)/mix/rt.o && \
	  $(GLCC) -std=gnu11 -O1 -D_GNU_SOURCE $(GLINC) -DNXGLUE_UNIT=ua -c tests/compile_a64.c -o $(B)/mix/a64.o && \
	  $(GLCC) -std=gnu11 -O1 -D_GNU_SOURCE $(GLINC32) -DNXGLUE_UNIT=ub -c tests/compile_a32.c -o $(B)/mix/a32.o && \
	  $(GLCC) -r -nostdlib -fuse-ld=lld $(B)/mix/rt.o $(B)/mix/a64.o $(B)/mix/a32.o -o $(B)/mix/app.o && \
	  nm --defined-only $(B)/mix/a64.o | awk '$$2 ~ /^[VW]$$/ {print $$3}' | sort -u > $(B)/mix/w64 && \
	  nm --defined-only $(B)/mix/a32.o | awk '$$2 ~ /^[VW]$$/ {print $$3}' | sort -u > $(B)/mix/w32 && \
	  comm -12 $(B)/mix/w64 $(B)/mix/w32 | diff -u tests/mix_weak.txt - && \
	  nm -u $(B)/mix/a32.o | awk '{print $$2}' | sort -u | comm -12 - tests/mix_a64only.txt > $(B)/mix/a32bad && \
	  { [ ! -s $(B)/mix/a32bad ] || { echo "mix-check: FAIL: the A32 unit calls the A64 layer (an A32 game would use A64 state; use the A32 name or the unit's link, e.g. nxrt_hle_alloc):"; cat $(B)/mix/a32bad; exit 1; }; } && \
	  echo "mix-check: ok (one link of the neutral lifter runtime + an A64 and an A32 unit; shared weak names = tests/mix_weak.txt; the A32 unit calls none of tests/mix_a64only.txt)"
test: lib test-unit abi-check binders-check skeleton-check mix-check
.PHONY: all lib test test-unit abi-check abi-update binders-check skeleton-check mix-check
