# nxglue. SPDX-License-Identifier: MIT
include $(dir $(lastword $(MAKEFILE_LIST)))../shared/toolchain.mk   # zig cc + gnu23 / c++23 (shared/toolchain.mk)
#   make             build/libnxglue.a (static; SDL3 headers needed, nothing else)
#   make test        G0: unit tests (fake event source, no window), SDL tests (dummy video driver), binder tests
#                    (binders against the modules' headers, module calls stubbed), abi-check, seam-check, cross-check,
#                    symbol-audit (CONTRACTS 7)
#   make abi-update  rewrite tests/abi/layout_lp64.txt after a deliberate layout change (NXGLUE_ABI on a real break)
# SDL3_PREFIX: where SDL3 lives (include/SDL3, lib/libSDL3.so). CC may be a cross compiler (library only).
# GFXHOST_INC, INPUTHOST_INC, SYSHOST_INC: the modules' include dirs for the binder tests and checks (default: this
# monorepo's modules/<m>/include). A binder whose module header is missing is skipped, and says so.
CC ?= cc
AR ?= ar
CFLAGS ?= -O2 -g
B ?= build
SDL3_PREFIX ?= $(HOME)/nxglue-deps/x86_64
WFLAGS := $(CSTD) -Wall -Wextra -Wpedantic -Werror
INC := -Iinclude -I$(SDL3_PREFIX)/include
SRC := $(wildcard src/*.c)
OBJ := $(patsubst src/%.c,$(B)/obj/%.o,$(SRC))
HDR := $(wildcard include/*.h) src/nxglue_int.h src/window_icon.inc
UNIT := t_loop t_quit
SDLT := t_sdl
TLD := -L$(SDL3_PREFIX)/lib -lSDL3 -Wl,-rpath,$(SDL3_PREFIX)/lib -lpthread
GFXHOST_INC ?= ../modules/gfx-host/include
INPUTHOST_INC ?= ../modules/input-host/include
SYSHOST_INC ?= ../modules/sys-host/include
BINDERS := $(wildcard binders/*.h)
# settings_desc.h: the one copy (CONTRACTS.md 5; nxglue_setup.h includes it)
SETDESC_INC ?= ../shared/settings
BINC := -Ibinders -I../shared/plat -I$(SETDESC_INC) -I$(GFXHOST_INC) -I$(INPUTHOST_INC) -I$(SYSHOST_INC)
export GFXHOST_INC INPUTHOST_INC SYSHOST_INC

all: $(B)/libnxglue.a
$(B)/obj/%.o: src/%.c $(HDR)
	@mkdir -p $(dir $@)
	$(CC) $(WFLAGS) $(CFLAGS) -fPIC -fvisibility=hidden -D_DEFAULT_SOURCE $(INC) -c $< -o $@
$(B)/libnxglue.a: $(OBJ)
	rm -f $@ && $(AR) rcs $@ $(OBJ)
$(B)/tests/%: tests/%.c tests/th.h tests/tu.h $(HDR) $(B)/libnxglue.a
	@mkdir -p $(dir $@)
	$(CC) $(CSTD) -Wall -Wextra -Werror $(CFLAGS) $(INC) -Itests $< $(B)/libnxglue.a $(TLD) -o $@
test-unit: $(addprefix $(B)/tests/,$(UNIT))
	@rc=0; for t in $(UNIT); do $(B)/tests/$$t || rc=1; done; exit $$rc
# The binders' tests need the gfx-host and input-host headers (not their libraries: the calls are stubbed)
$(B)/tests/t_binders: binders/tests/t_binders.c tests/th.h tests/tu.h $(HDR) $(BINDERS) $(B)/libnxglue.a
	@mkdir -p $(dir $@)
	$(CC) $(CSTD) -Wall -Wextra -Werror $(CFLAGS) $(INC) -Itests $(BINC) $< $(B)/libnxglue.a $(TLD) -o $@
# The setup binder (nxglue_setup.h): the same, with the sys-host setup engine and the gfx-host screen view stubbed
$(B)/tests/t_binder_setup: binders/tests/t_binder_setup.c tests/th.h tests/tu.h $(HDR) $(BINDERS) $(B)/libnxglue.a
	@mkdir -p $(dir $@)
	$(CC) $(CSTD) -Wall -Wextra -Werror $(CFLAGS) $(INC) -Itests $(BINC) $< $(B)/libnxglue.a $(TLD) -o $@
test-binders:
	@if [ -f $(GFXHOST_INC)/gfxhost_menu.h ] && [ -f $(INPUTHOST_INC)/sdl/inputhost_sdl.h ] && [ -f $(SYSHOST_INC)/syshost.h ]; then \
	    $(MAKE) --no-print-directory $(B)/tests/t_binders $(B)/tests/t_binder_setup && $(B)/tests/t_binders && $(B)/tests/t_binder_setup; \
	else echo "test-binders: skipped (no gfx-host / input-host headers at $(GFXHOST_INC), $(INPUTHOST_INC))"; fi
test-sdl: $(addprefix $(B)/tests/,$(SDLT))
	@rc=0; for t in $(SDLT); do SDL_VIDEO_DRIVER=dummy SDL_AUDIO_DRIVER=dummy $(B)/tests/$$t || rc=1; done; exit $$rc
$(B)/abi/layout: tests/abi/layout.c $(HDR)
	@mkdir -p $(dir $@)
	$(CC) $(CSTD) $(INC) $< -o $@
abi-check: $(B)/abi/layout
	@$(B)/abi/layout | diff -u tests/abi/layout_lp64.txt - && echo "abi-check: ok (NXGLUE_ABI $$($(B)/abi/layout | sed -n 's/^NXGLUE_ABI //p'))"
abi-update: $(B)/abi/layout
	$(B)/abi/layout > tests/abi/layout_lp64.txt
seam-check:
	@sh tools/seam_check.sh
cross-check:
	@SDL3_PREFIX=$(SDL3_PREFIX) NXGLUE_WINCC="$(NXGLUE_WINCC)" sh tools/cross_check.sh
symbol-audit: $(B)/libnxglue.a
	@SDL3_PREFIX=$(SDL3_PREFIX) sh tools/symbol_audit.sh $(B)/libnxglue.a
test: test-unit test-sdl test-binders test-rt-headers abi-check seam-check cross-check symbol-audit
test-rt-headers:
	@env -u GFXHOST_INC -u INPUTHOST_INC -u SYSHOST_INC $(MAKE) --no-print-directory -C rt binders-check
.PHONY: all test test-rt-headers test-unit test-sdl test-binders abi-check abi-update seam-check cross-check symbol-audit
