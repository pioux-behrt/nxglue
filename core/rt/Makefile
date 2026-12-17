# nxglue runtime core (core/rt). SPDX-License-Identifier: MIT
include $(dir $(lastword $(MAKEFILE_LIST)))../../shared/toolchain.mk   # zig cc + gnu23 / c++23 (shared/toolchain.mk)
#   make             build/libnxglue_rt.a (static; system headers + pthread; main.c alone needs the core's header)
#   make test        G0: the unit tests (fake CPU, no game, no GPU), the regression variants, abi-check, rules
#   make test-asan   the same tests under AddressSanitizer + UndefinedBehaviorSanitizer
#   make abi-update  rewrite tests/abi/layout_lp64.txt after a deliberate layout change (NXGLUE_ABI on a real break)
# SDL3_PREFIX: where SDL3's headers live (the core's nxglue.h includes them; only src/main.c needs it).
CC ?= cc
AR ?= ar
CFLAGS ?= -O2 -g
B ?= build
SDL3_PREFIX ?= $(HOME)/nxglue-deps/x86_64
WFLAGS := $(CSTD) -Wall -Wextra -Wpedantic -Werror
INC := -Iinclude -I../../shared/settings -I../../shared/plat   # settings_desc.h (the cheats list, CONTRACTS 13); shared/plat (OS primitives)
SRC := $(wildcard src/*.c src/kernel/*.c src/loader/*.c src/ipc/*.c)
OBJ := $(patsubst src/%.c,$(B)/obj/%.o,$(SRC))
HDR := $(wildcard include/*.h) src/kernel/internal.h ../../shared/settings/settings_desc.h
TESTS := t_handle t_time t_mem t_thread t_gate t_sync t_arbiter t_waitsync t_svc t_reboot t_loader t_ipc t_stress t_trace t_sdk t_fiber t_elf32 t_cheats t_hookrows t_ident t_suspend t_kobj
THDR := tests/tk.h tests/tools/nsogen.h ../tests/th.h src/ipc/ipc_internal.h
STATIC ?=
TLD := $(STATIC) -lpthread -ldl

all: lib
lib: $(B)/libnxglue_rt.a
$(B)/obj/main.o: src/main.c $(HDR)
	@mkdir -p $(dir $@)
	$(CC) $(WFLAGS) $(CFLAGS) $(XFLAGS) -fPIC -fvisibility=hidden -D_GNU_SOURCE $(INC) -I../include -I$(SDL3_PREFIX)/include -c $< -o $@
$(B)/obj/%.o: src/%.c $(HDR)
	@mkdir -p $(dir $@)
	$(CC) $(WFLAGS) $(CFLAGS) $(XFLAGS) -fPIC -fvisibility=hidden -D_GNU_SOURCE $(INC) -c $< -o $@
$(B)/libnxglue_rt.a: $(OBJ)
	rm -f $@ && $(AR) rcs $@ $(OBJ)
$(B)/tests/%: tests/%.c $(THDR) $(HDR) tools/trace_replay.c $(B)/libnxglue_rt.a
	@mkdir -p $(dir $@)
	$(CC) $(CSTD) -Wall -Wextra -Werror $(CFLAGS) $(XFLAGS) $(INC) -Itests -I../tests $< $(B)/libnxglue_rt.a $(TLD) -o $@
# (a cross build: make tests-build B=build/a64 CC=aarch64-linux-gnu-gcc AR=aarch64-linux-gnu-ar STATIC=-static, run on the board)
tests-build: $(addprefix $(B)/tests/,$(TESTS)) $(B)/tests/t_bridge $(B)/tests/t_nxmod $(B)/tests/t_bridge_mods
# the kernel-free run-ident object alone (nxglue_ident.h): no kernel symbol may be needed to link it
$(B)/tests/t_ident_alone: tests/t_ident_alone.c include/nxglue_ident.h $(B)/obj/ident_line.o
	@mkdir -p $(dir $@)
	$(CC) $(CSTD) -Wall -Wextra -Werror $(CFLAGS) $(XFLAGS) $(INC) $< $(B)/obj/ident_line.o -lpthread -o $@
test-unit: $(addprefix $(B)/tests/,$(TESTS)) $(B)/tests/t_ident_alone
	@rc=0; for t in $(TESTS) t_ident_alone; do $(B)/tests/$$t || rc=1; done; exit $$rc

# G0 row wine-unit (windows-android plan W3, 5.4): the unit tests built for x86_64-windows-gnu with the tree's zig and
# run under Wine on a Linux build box (tools/wine-unit.sh). Wine is a black-box runner here, never a G1 verdict.
# WINE: the wine binary (default: the pinned portable build in nxglue-deps; a build job names that folder in
# BUILDSLOT_SYNC). WINE_TESTS: the suites that run (TESTS but t_svc t_loader t_ipc t_trace t_elf32 t_ident, whose own test code is POSIX-only yet).
WINE ?= $(HOME)/nxglue-deps/wine/wine-11.0-amd64-wow64/bin/wine
WINE_TESTS ?= t_handle t_time t_mem t_thread t_gate t_sync t_arbiter t_waitsync t_reboot t_stress t_sdk t_fiber t_cheats t_hookrows t_suspend t_kobj
WB := build/win
test-wine:
	$(MAKE) NXGLUE_ZTARGET=x86_64-windows-gnu B=$(WB) wine-build
	@bash tools/wine-unit.sh "$(WINE)" "$(abspath $(WB))/wineprefix" $(addprefix $(WB)/tests/,$(addsuffix .exe,$(WINE_TESTS) t_ident_alone))
wine-build: $(addprefix $(B)/tests/,$(addsuffix .exe,$(WINE_TESTS) t_ident_alone))
$(B)/tests/%.exe: tests/%.c $(THDR) $(HDR) $(B)/libnxglue_rt.a
	@mkdir -p $(dir $@)
	$(CC) $(CSTD) -Wall -Wextra -Werror $(CFLAGS) $(XFLAGS) $(INC) -Itests -I../tests $< $(B)/libnxglue_rt.a -lpthread -o $@
$(B)/tests/t_ident_alone.exe: tests/t_ident_alone.c include/nxglue_ident.h $(B)/obj/ident_line.o
	@mkdir -p $(dir $@)
	$(CC) $(CSTD) -Wall -Wextra -Werror $(CFLAGS) $(XFLAGS) $(INC) $< $(B)/obj/ident_line.o -lpthread -o $@

# The regression tests must catch the faults they are named for: the same tests against the library built with the
# old condvar code (timeout retakes the mutex; a wake racing the timeout counts as a timeout) and without the
# "already ours" check must FAIL (tests/variants.sh).
test-variants:
	@sh tests/variants.sh "$(MAKE)" "$(B)"

$(B)/abi/layout: tests/abi/layout.c $(HDR)
	@mkdir -p $(dir $@)
	$(CC) $(CSTD) $(INC) $< -o $@
abi-check: $(B)/abi/layout
	@$(B)/abi/layout | diff -u tests/abi/layout_lp64.txt - && echo "abi-check: ok (NXGLUE_ABI $$($(B)/abi/layout | sed -n 's/^NXGLUE_ABI //p'))"
	@echo '#include "nxglue_rt.h"' | $(CC) -std=c11 -Wall -Wextra -Wpedantic -Werror $(INC) -fsyntax-only -x c - && \
	  echo '#include "nxglue_rt_testing.h"' | c++ -std=c++17 -Wall -Wextra -Werror $(INC) -fsyntax-only -x c++ - && echo "abi-check: headers compile as C11 and C++17"
abi-update: $(B)/abi/layout
	$(B)/abi/layout > tests/abi/layout_lp64.txt
rules-check: $(B)/libnxglue_rt.a $(B)/libnxglue_rt_bridge.a
	@sh tests/rules.sh $(B)
# The bridge (layer rt-bridge): the one archive that includes and links the modules; its tests use a fake sys-host.
SYSHOST_INC ?= ../../modules/sys-host/include
INPUTHOST_INC ?= ../../modules/input-host/include
AUDIOHOST_DIR ?= ../../modules/audio-host
AUDIOHOST_INC ?= $(AUDIOHOST_DIR)/include
BINC := -Ibridge -I$(SYSHOST_INC) -I$(AUDIOHOST_INC) -I$(INPUTHOST_INC) $(INC)
BSRC := $(wildcard bridge/*.c)
BOBJ := $(patsubst bridge/%.c,$(B)/bridge/%.o,$(BSRC))
bridge: $(B)/libnxglue_rt_bridge.a
$(B)/bridge/%.o: bridge/%.c bridge/nxglue_rt_bridge.h bridge/bridge_internal.h $(HDR)
	@mkdir -p $(dir $@)
	$(CC) $(WFLAGS) $(CFLAGS) $(XFLAGS) -fPIC -fvisibility=hidden -D_GNU_SOURCE $(BINC) -c $< -o $@
$(B)/libnxglue_rt_bridge.a: $(BOBJ)
	rm -f $@ && $(AR) rcs $@ $(BOBJ)
$(B)/tests/t_bridge: bridge/tests/t_bridge.c bridge/tests/fake_syshost.c bridge/tests/fake_syshost.h $(B)/libnxglue_rt_bridge.a $(B)/libnxglue_rt.a
	@mkdir -p $(dir $@)
	$(CC) $(CSTD) -Wall -Wextra -Werror $(CFLAGS) $(XFLAGS) $(BINC) -Ibridge/tests -I../tests bridge/tests/t_bridge.c bridge/tests/fake_syshost.c \
	  $(B)/libnxglue_rt_bridge.a $(B)/libnxglue_rt.a $(TLD) -o $@
# tools: the trace reader / replayer (CONTRACTS 11)
$(B)/tools/trace_replay: tools/trace_replay.c include/nxglue_rt_trace.h $(B)/libnxglue_rt.a
	@mkdir -p $(dir $@)
	$(CC) $(CSTD) -Wall -Wextra -Werror $(CFLAGS) $(XFLAGS) -D_GNU_SOURCE $(INC) $< $(B)/libnxglue_rt.a $(TLD) -o $@
$(B)/tools/bench_svc: tests/bench_svc.c $(HDR) $(B)/libnxglue_rt.a
	@mkdir -p $(dir $@)
	$(CC) $(CSTD) -Wall -Wextra -Werror $(CFLAGS) $(XFLAGS) -D_GNU_SOURCE $(INC) $< $(B)/libnxglue_rt.a $(TLD) -o $@
tools: $(B)/tools/trace_replay $(B)/tools/bench_svc
bench: $(B)/tools/bench_svc
	@$(B)/tools/bench_svc
# the audio side on the real audio-host (its archives built here) and the same fake sys-host
AH_B := $(abspath $(B))/audio-host
$(AH_B)/libaudiohost.a: FORCE_AH
	@$(MAKE) --no-print-directory -C $(AUDIOHOST_DIR) B=$(AH_B) CC="$(CC)" CFLAGS="-O2 -g" $(AH_B)/libaudiohost.a $(AH_B)/libaudiohost_core.a
FORCE_AH:
$(B)/tests/t_bridge_audio: bridge/tests/t_bridge_audio.c bridge/tests/fake_syshost.c bridge/tests/fake_syshost.h $(B)/libnxglue_rt_bridge.a $(B)/libnxglue_rt.a $(AH_B)/libaudiohost.a
	@mkdir -p $(dir $@)
	$(CC) $(CSTD) -Wall -Wextra -Werror $(CFLAGS) $(XFLAGS) $(BINC) -Ibridge/tests -I../tests bridge/tests/t_bridge_audio.c bridge/tests/fake_syshost.c \
	  $(B)/libnxglue_rt_bridge.a $(B)/libnxglue_rt.a $(AH_B)/libaudiohost.a $(AH_B)/libaudiohost_core.a $(TLD) -lm -o $@
# the RomFS side on sys-host's own romfs.c (self-contained: no instance, no archive)
# sys-host NUP zstd unit (unmodified libzstd decoder, flags as in modules/sys-host/Makefile)
$(B)/nup_zstd.o: $(SYSHOST_INC)/../src/front/nup_zstd.c
	@mkdir -p $(dir $@)
	$(CC) -std=c11 -w $(CFLAGS) $(XFLAGS) -I../../shared/third_party/zstd -I../../shared/third_party/zstd/common -I$(SYSHOST_INC)/../src/front -c $< -o $@
$(B)/tests/t_bridge_romfs: bridge/tests/t_bridge_romfs.c bridge/romfs.c $(SYSHOST_INC)/../src/front/romfs.c $(SYSHOST_INC)/../src/front/gamedata.c $(SYSHOST_INC)/../src/front/gamedata_plugin.c $(SYSHOST_INC)/../src/front/nup.c $(SYSHOST_INC)/../src/front/nup_index.c $(B)/nup_zstd.o $(B)/libnxglue_rt.a
	@mkdir -p $(dir $@)
	$(CC) $(CSTD) -Wall -Wextra -Werror $(CFLAGS) $(XFLAGS) -D_GNU_SOURCE $(BINC) -I../tests bridge/tests/t_bridge_romfs.c bridge/romfs.c \
	  $(SYSHOST_INC)/../src/front/romfs.c $(SYSHOST_INC)/../src/front/gamedata.c $(SYSHOST_INC)/../src/front/gamedata_plugin.c $(SYSHOST_INC)/../src/front/nup.c $(SYSHOST_INC)/../src/front/nup_index.c $(B)/nup_zstd.o $(B)/libnxglue_rt.a $(TLD) -ldl -lm -o $@
# nxmod (modding M2b): bridge/nxmod.c against a synthetic main and a fake sys-host mod list (no sys-host link)
$(B)/tests/t_nxmod: bridge/tests/t_nxmod.c bridge/nxmod.c bridge/nxmod.h bridge/bridge_internal.h $(THDR) $(B)/libnxglue_rt.a
	@mkdir -p $(dir $@)
	$(CC) $(CSTD) -Wall -Wextra -Wpedantic -Werror $(CFLAGS) $(XFLAGS) -D_GNU_SOURCE $(BINC) -Itests -I../tests bridge/tests/t_nxmod.c bridge/nxmod.c \
	  $(B)/libnxglue_rt.a $(TLD) -o $@
# the library's mods list (core-rt/20261206-mods-page): bridge/mods.c against a fake sys-host scan (no sys-host link)
$(B)/tests/t_bridge_mods: bridge/tests/t_bridge_mods.c bridge/mods.c bridge/nxglue_rt_bridge.h bridge/bridge_internal.h $(THDR) $(B)/libnxglue_rt.a
	@mkdir -p $(dir $@)
	$(CC) $(CSTD) -Wall -Wextra -Wpedantic -Werror $(CFLAGS) $(XFLAGS) -D_GNU_SOURCE $(BINC) -I../tests bridge/tests/t_bridge_mods.c bridge/mods.c \
	  $(B)/libnxglue_rt.a $(TLD) -o $@
test-bridge: $(B)/tests/t_bridge $(B)/tests/t_bridge_audio $(B)/tests/t_bridge_romfs $(B)/tests/t_nxmod $(B)/tests/t_bridge_mods
	@$(B)/tests/t_nxmod
	@$(B)/tests/t_bridge_mods
	@$(B)/tests/t_bridge
	@$(B)/tests/t_bridge_romfs
	@$(B)/tests/t_bridge_audio

# The binder and compat headers (layer rt-binders) against guest-lifter's headers: compile-only, -Werror; also
# guest-lifter's header-only runtime (guestlifter_rt.h implementation: dispatch + fnprof + the A32 layer, guest-lifter r21: one
# guest-kind-neutral runtime, GLINCRT = guest-lifter GUESTLIFTER_RT_CFLAGS) with the compat headers first on the include path (as a
# port builds it), and refused with GUESTLIFTER_A32 (an A32 unit's flags never reach it).
GL ?= ../../modules/guest-lifter
GLCC ?= clang   # (guest-lifter headers use clang builtins, as the ports build them)
# (nxglue_rt_hooks.h's catch-up driver reads the port entry, gfx-host, input-host and sys-host headers: last on the path)
HOOKS_INC := -I../port/include -I../../modules/gfx-host/include -I$(INPUTHOST_INC) -I$(SYSHOST_INC)
GLINC := -Ibinders/tests/port -Ibinders/compat -Ibinders -I$(GL)/include/guestlifter -I$(SYSHOST_INC) $(INC) $(HOOKS_INC)
GLINCRT := -Ibinders/tests/port -Ibinders/compat -Ibinders -I$(GL)/include/guestlifter -I$(GL)/include/guestlifter/a32 -I$(GL)/include/guestlifter/rt/a32 -I$(SYSHOST_INC) $(INC) $(HOOKS_INC)
binders-check:
	@$(GLCC) --version 2>/dev/null | grep -qi clang || { echo "binders-check: GLCC=$(GLCC) is not clang; gcc nested functions hide a lost closing brace in a binder header (hooks-brace 12-08)"; exit 1; }
	@$(GLCC) $(CSTD) -Wall -Wextra -Werror -D_GNU_SOURCE $(GLINC) -fsyntax-only binders/tests/compile.c && \
	  $(GLCC) $(CSTD) -Wall -Wextra -Werror -D_GNU_SOURCE $(GLINC) -I$(SYSHOST_INC) -fsyntax-only binders/tests/compile_diag.c && \
	  printf '#define GUESTLIFTER_RT_IMPLEMENTATION\n#include "guestlifter_rt.h"\n' | \
	    $(GLCC) $(CSTD) -Wall -Wextra -Werror -Wno-format -D_GNU_SOURCE $(GLINCRT) -x c -fsyntax-only - && \
	  ! printf '#define GUESTLIFTER_RT_IMPLEMENTATION\n#include "guestlifter_rt.h"\n' | \
	    $(GLCC) $(CSTD) -D_GNU_SOURCE $(GLINC32) -x c -fsyntax-only - 2>/dev/null && \
	  $(GLCC) $(CSTD) -Wall -Wextra -Werror -D_GNU_SOURCE $(GLINC) -I../../modules/gfx-host/include -include gfxhost.h -fsyntax-only binders/tests/compile_nvn.c && \
	  $(GLCC) $(CSTD) -Wall -Wextra -Werror -D_GNU_SOURCE $(GLINC) -Ibridge -I$(SYSHOST_INC) -I$(AUDIOHOST_INC) -I$(INPUTHOST_INC) -fsyntax-only binders/tests/compile_hid.c && \
	  $(GLCC) $(CSTD) -Wall -Wextra -Werror -D_GNU_SOURCE $(GLINC32) -fsyntax-only binders/tests/compile32.c && \
	  echo "binders-check: ok (binder + compat against guest-lifter $$(cat $(GL)/VERSION 2>/dev/null); the guestlifter_rt.h implementation (A64 + A32 layer; refused with GUESTLIFTER_A32); the NVN binder; the hid binder; the A32 binder; the diag binder)"
# (A32: guest-lifter GUESTLIFTER_RT_CFLAGS for arch = a32)
GLINC32 := -DGUESTLIFTER_A32=1 -Ibinders/tests/port -Ibinders/compat -Ibinders -I$(GL)/include/guestlifter/a32 -I$(GL)/include/guestlifter -I$(GL)/include/guestlifter/rt/a32 -I$(SYSHOST_INC) $(INC) $(HOOKS_INC)
# The A32 binder run against the library: AAPCS32 thread start and SVCs through guest-lifter rt/a32/svc32_impl.h
$(B)/tests/run32: binders/tests/run32.c binders/nxglue_rt_guestlifter32.h $(GL)/include/guestlifter/rt/a32/svc32_impl.h $(HDR) $(B)/libnxglue_rt.a
	@mkdir -p $(dir $@)
	$(GLCC) $(CSTD) -Wall -Wextra -Werror -Wno-format -D_GNU_SOURCE $(GLINC32) -I../tests $(CFLAGS) binders/tests/run32.c $(B)/libnxglue_rt.a -lpthread -ldl -o $@
binders-run32: $(B)/tests/run32
	@$(B)/tests/run32
# The software keyboard rows' pure part (arg fields, UTF-16 / UTF-8, the answer): binders/nxglue_rt_swkbd.h
$(B)/tests/t_swkbd: binders/tests/t_swkbd.c binders/nxglue_rt_swkbd.h
	@mkdir -p $(dir $@)
	$(CC) $(CSTD) -Wall -Wextra -Werror -D_GNU_SOURCE -Ibinders $(CFLAGS) binders/tests/t_swkbd.c -o $@
# The movie binder's player input (shape entry-defaults e): the bridge's registration by default, the port's macros
# over it (-DTST_OVERRIDE); a fake sys-host movie entry, bridge/movie_input.c compiled in
MOVIE_T_DEPS := binders/tests/t_movie.c binders/nxglue_rt_movie.h bridge/movie_input.c bridge/nxglue_rt_bridge.h $(HDR) $(B)/libnxglue_rt.a
$(B)/tests/t_movie: $(MOVIE_T_DEPS)
	@mkdir -p $(dir $@)
	$(GLCC) $(CSTD) -Wall -Wextra -Werror -D_GNU_SOURCE $(GLINC) -Ibridge -I$(SYSHOST_INC) -I$(AUDIOHOST_INC) -I$(INPUTHOST_INC) $(CFLAGS) binders/tests/t_movie.c bridge/movie_input.c $(B)/libnxglue_rt.a -lpthread -ldl -o $@
$(B)/tests/t_movie_ovr: $(MOVIE_T_DEPS)
	@mkdir -p $(dir $@)
	$(GLCC) $(CSTD) -Wall -Wextra -Werror -D_GNU_SOURCE -DTST_OVERRIDE $(GLINC) -Ibridge -I$(SYSHOST_INC) -I$(AUDIOHOST_INC) -I$(INPUTHOST_INC) $(CFLAGS) binders/tests/t_movie.c bridge/movie_input.c $(B)/libnxglue_rt.a -lpthread -ldl -o $@
binders-movie: $(B)/tests/t_movie $(B)/tests/t_movie_ovr
	@$(B)/tests/t_movie && $(B)/tests/t_movie_ovr
$(B)/tests/t_swkbd_rows: binders/tests/t_swkbd_rows.c binders/nxglue_rt_swkbd.h
	@mkdir -p $(dir $@)
	$(CC) $(CSTD) -Wall -Wextra -Werror -D_GNU_SOURCE -Ibinders $(CFLAGS) binders/tests/t_swkbd_rows.c -o $@
$(B)/tests/t_swkbd_rows32: binders/tests/t_swkbd_rows.c binders/nxglue_rt_swkbd.h
	@mkdir -p $(dir $@)
	$(CC) $(CSTD) -Wall -Wextra -Werror -D_GNU_SOURCE -DT_SWKBD_A32=1 -Ibinders $(CFLAGS) binders/tests/t_swkbd_rows.c -o $@
binders-swkbd: $(B)/tests/t_swkbd $(B)/tests/t_swkbd_rows $(B)/tests/t_swkbd_rows32
	@$(B)/tests/t_swkbd && $(B)/tests/t_swkbd_rows && $(B)/tests/t_swkbd_rows32

# The game hooks binder (binders/nxglue_rt_hooks.h): hook tables (fn rows, hook + ctx rows, kept bodies), the guest call, the
# safe peek, the adrp decoder; A64 and A32
$(B)/tests/t_hooks: binders/tests/t_hooks.c binders/tests/hooks_catchup_stubs.h binders/nxglue_rt_hooks.h binders/nxglue_rt_al.h $(HDR)
	@mkdir -p $(dir $@)
	$(GLCC) $(CSTD) -Wall -Wextra -Werror -D_GNU_SOURCE $(GLINC) $(CFLAGS) binders/tests/t_hooks.c -o $@
$(B)/tests/t_hooks32: binders/tests/t_hooks32.c binders/tests/hooks_catchup_stubs.h binders/nxglue_rt_hooks.h $(HDR)
	@mkdir -p $(dir $@)
	$(GLCC) $(CSTD) -Wall -Wextra -Werror -D_GNU_SOURCE $(GLINC32) $(CFLAGS) binders/tests/t_hooks32.c -o $@
# kept bodies across the app / game code library boundary: a gamelib-unit stand-in (-fPIC -shared -fvisibility=hidden,
# as ports build it) loaded by dlopen; the app with -rdynamic (registry found) and without (NOEXPORT)
$(B)/tests/t_hooks_keep_lib.so: binders/tests/t_hooks_keep_lib.c binders/nxglue_rt_hooks.h binders/compat/gamelib.h $(HDR)
	@mkdir -p $(dir $@)
	$(GLCC) $(CSTD) -Wall -Wextra -Werror -D_GNU_SOURCE -fPIC -shared -fvisibility=hidden $(GLINC) $(CFLAGS) binders/tests/t_hooks_keep_lib.c -o $@
$(B)/tests/t_hooks_keep: binders/tests/t_hooks_keep.c binders/nxglue_rt_hooks.h $(HDR)
	@mkdir -p $(dir $@)
	$(GLCC) $(CSTD) -Wall -Wextra -Werror -D_GNU_SOURCE $(GLINC) $(CFLAGS) -rdynamic binders/tests/t_hooks_keep.c -o $@ -ldl
$(B)/tests/t_hooks_keep_noexport: binders/tests/t_hooks_keep.c binders/nxglue_rt_hooks.h $(HDR)
	@mkdir -p $(dir $@)
	$(GLCC) $(CSTD) -Wall -Wextra -Werror -D_GNU_SOURCE -DNOEXPORT $(GLINC) $(CFLAGS) binders/tests/t_hooks_keep.c -o $@ -ldl
binders-hooks: $(B)/tests/t_hooks $(B)/tests/t_hooks32 $(B)/tests/t_hooks_keep $(B)/tests/t_hooks_keep_noexport $(B)/tests/t_hooks_keep_lib.so
	@$(B)/tests/t_hooks && $(B)/tests/t_hooks32 && $(B)/tests/t_hooks_keep $(B)/tests/t_hooks_keep_lib.so && \
	  $(B)/tests/t_hooks_keep_noexport $(B)/tests/t_hooks_keep_lib.so

# The diag binder in table mode (the port entry's form, shape sdk-rows e): lookup, run-time prefix, weak bodies
$(B)/tests/t_diag_rows: binders/tests/t_diag_rows.c binders/tests/t_diag_rows_port.c binders/nxglue_rt_diag.h $(HDR) $(B)/libnxglue_rt.a
	@mkdir -p $(dir $@)
	$(GLCC) $(CSTD) -Wall -Wextra -Werror -D_GNU_SOURCE $(GLINC) -I$(SYSHOST_INC) $(CFLAGS) binders/tests/t_diag_rows.c binders/tests/t_diag_rows_port.c $(B)/libnxglue_rt.a -lpthread -ldl -o $@
binders-diag: $(B)/tests/t_diag_rows
	@$(B)/tests/t_diag_rows

test: lib bridge tools test-unit test-bridge test-variants abi-check rules-check binders-check binders-run32 binders-swkbd binders-hooks binders-diag binders-movie binders-threadname binders-fibers binders-glslc binders-plfont binders-textcrawl
# The thread-name rows (the port entry's, shape sdk-rows-2 f) with a fake guest SDK on real core/rt threads
$(B)/tests/t_threadname_rows: binders/tests/t_threadname_rows.c binders/nxglue_rt_threadname.h $(HDR) $(THDR) $(B)/libnxglue_rt.a
	@mkdir -p $(dir $@)
	$(GLCC) $(CSTD) -Wall -Wextra -Werror -D_GNU_SOURCE $(GLINC) -Itests -I../tests $(CFLAGS) binders/tests/t_threadname_rows.c $(B)/libnxglue_rt.a -lpthread -ldl -o $@
binders-threadname: $(B)/tests/t_threadname_rows
	@$(B)/tests/t_threadname_rows
# The fiber rows in table mode (the port entry's form, shape sdk-rows-2 g): only with NXRT_F_FIBERS
$(B)/tests/t_fiber_rows: binders/tests/t_fiber_rows.c binders/nxglue_rt_guestlifter_fibers.h $(HDR) $(B)/libnxglue_rt.a
	@mkdir -p $(dir $@)
	$(GLCC) $(CSTD) -Wall -Wextra -Werror -D_GNU_SOURCE $(GLINC) $(CFLAGS) binders/tests/t_fiber_rows.c $(B)/libnxglue_rt.a -lpthread -ldl -o $@
binders-fibers: $(B)/tests/t_fiber_rows
	@$(B)/tests/t_fiber_rows
# The glslc rows (the port entry's, shape sdk-rows-3 i): names, answers, Compile* FATAL with the caller (fake loader lookup)
$(B)/tests/t_glslc_rows: binders/tests/t_glslc_rows.c binders/nxglue_rt_glslc.h $(HDR)
	@mkdir -p $(dir $@)
	$(GLCC) $(CSTD) -Wall -Wextra -Werror -D_GNU_SOURCE $(GLINC) $(CFLAGS) binders/tests/t_glslc_rows.c -o $@
binders-glslc: $(B)/tests/t_glslc_rows
	@$(B)/tests/t_glslc_rows
# nn::pl::GetSharedFont (the port entry's row, shape sdk-rows-3 j) over a fake syshost_pl_font
$(B)/tests/t_plfont_rows: binders/tests/t_plfont_rows.c binders/nxglue_rt_plfont.h $(HDR)
	@mkdir -p $(dir $@)
	$(GLCC) $(CSTD) -Wall -Wextra -Werror -D_GNU_SOURCE $(GLINC) -I$(SYSHOST_INC) $(CFLAGS) binders/tests/t_plfont_rows.c -o $@
binders-plfont: $(B)/tests/t_plfont_rows
	@$(B)/tests/t_plfont_rows

# The dialogue text driver (binders/nxglue_rt_textcrawl.h, A64): the resolver on a synthetic module, the modes, not found
$(B)/tests/t_textcrawl: binders/tests/t_textcrawl.c binders/nxglue_rt_textcrawl.h binders/nxglue_rt_hooks.h $(HDR)
	@mkdir -p $(dir $@)
	$(GLCC) $(CSTD) -Wall -Wextra -Werror -D_GNU_SOURCE $(GLINC) $(CFLAGS) binders/tests/t_textcrawl.c -o $@
binders-textcrawl: $(B)/tests/t_textcrawl
	@$(B)/tests/t_textcrawl

test-asan:
	$(MAKE) B=build/asan CFLAGS="-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined -fno-omit-frame-pointer -DNXRT_DEBUG" test-unit test-bridge
# ThreadSanitizer: every suite (stress 10 s per case); `make test-stress`: the stress cases for 60 s each.
test-tsan:
	$(MAKE) B=build/tsan CFLAGS="-O1 -g -fsanitize=thread -fno-omit-frame-pointer -DNXRT_DEBUG" test-unit test-bridge
test-stress: $(B)/tests/t_stress
	NXRT_STRESS_S=$${NXRT_STRESS_S:-60} TH_TIMEOUT=300 $(B)/tests/t_stress
test-debug:
	$(MAKE) B=build/debug CFLAGS="-O1 -g -DNXRT_DEBUG" test-unit test-bridge

.PHONY: bench tools tests-build test-tsan test-stress binders-check binders-run32 binders-swkbd binders-hooks binders-diag binders-movie binders-threadname binders-fibers binders-glslc binders-plfont binders-textcrawl bridge test-bridge all lib test test-unit test-variants abi-check abi-update rules-check test-asan test-debug test-wine wine-build
