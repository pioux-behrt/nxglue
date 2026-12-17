# input-host. SPDX-License-Identifier: MIT
include $(dir $(lastword $(MAKEFILE_LIST)))../../shared/toolchain.mk   # zig cc + gnu23 / c++23 (shared/toolchain.mk)
#   make              build/libinputhost.a (the M1 core + fake and replay back ends; no SDL anywhere in it)
#   make test         unit tests + the SDL3 back-end tests + the seam and vendor checks
#   make test-unit    tests/unit (core only, no SDL)
#   make trace-update rewrite tests/traces/*.golden (T1) from the library
#   make seam-check / vendor-check
#   make example      build and run examples/minimal.c against libinputhost.a alone (docs/STANDALONE.md)
# The SDL3 tests (tests/sdl) need an SDL3 prefix (headers + libSDL3.so), SDL3_PREFIX=<dir>; without one they are
# skipped with a message, the rest of `make test` still runs. (The legacy characterisation harness and its frozen
# snapshot were removed at the nxglue import; their history stays in git.)
CC ?= cc
CFLAGS ?= -O2 -g
B ?= build
# settings_desc.h + setdesc_conformance.h: the one copy (CONTRACTS.md 5); a build outside the monorepo sets it
SETDESC_INC ?= ../../shared/settings
WFLAGS := $(CSTD) -Wall -Wextra -Wpedantic -Werror -Wno-missing-field-initializers -D_GNU_SOURCE -pthread
GIT_REV := $(shell git rev-parse --short=12 HEAD 2>/dev/null || echo unknown)
LIBFLAGS := -fvisibility=hidden -fPIC

CORE_SRC := $(wildcard src/core/*.c)
CORE_OBJ := $(patsubst src/core/%.c,$(B)/core/%.o,$(CORE_SRC))
# The seam (CONTRACTS section 2): the core sees only its own folder and the public header
CORE_INC := -Iinclude -I$(SETDESC_INC) -Isrc/core

all: $(B)/libinputhost.a

CORE_HDR := $(wildcard include/inputhost*.h) $(SETDESC_INC)/settings_desc.h $(wildcard src/core/*.h)
$(B)/core/%.o: src/core/%.c $(CORE_HDR)
	@mkdir -p $(@D)
	$(CC) $(WFLAGS) $(CFLAGS) $(LIBFLAGS) $(CORE_INC) -DINPUTHOST_GIT_REV='"$(GIT_REV)"' -c $< -o $@
# the menu rows as a shared settings list (include/inputhost_setdesc.h): public calls only, outside the core's seam
SETDESC_OBJ := $(B)/setdesc/setdesc.o
$(B)/setdesc/%.o: src/setdesc/%.c $(CORE_HDR)
	@mkdir -p $(@D)
	$(CC) $(WFLAGS) $(CFLAGS) $(LIBFLAGS) -Iinclude -I$(SETDESC_INC) -c $< -o $@
# the guest SDK rows (include/guest/inputhost_sdk.h, CONTRACTS 7): outside the core seam, they name guest shapes
GUEST_HDR := $(wildcard include/guest/*.h)
GUEST_OBJ := $(patsubst src/guest/%.c,$(B)/guest/%.o,$(wildcard src/guest/*.c))
$(B)/guest/%.o: src/guest/%.c $(GUEST_HDR) $(wildcard src/guest/*.h) $(CORE_HDR) profiles/switch_layout.h
	@mkdir -p $(@D)
	$(CC) $(WFLAGS) $(CFLAGS) $(LIBFLAGS) -Iinclude/guest -Iinclude -I$(SETDESC_INC) -Iprofiles -c $< -o $@
$(B)/libinputhost.a: $(CORE_OBJ) $(SETDESC_OBJ) $(GUEST_OBJ)
	@rm -f $@
	ar rcs $@ $^

# ---- unit tests (core only)
UNIT_TESTS := $(patsubst tests/unit/%.c,%,$(wildcard tests/unit/t_*.c))
TFLAGS := $(CSTD) -Wall -Wextra -Werror -Wno-missing-field-initializers -D_GNU_SOURCE -Iinclude -I$(SETDESC_INC) -Iprofiles -pthread
LDLIBS := -lpthread -lm
$(B)/tests/%: tests/unit/%.c tests/th.h tests/unit/tu.h $(CORE_HDR) $(GUEST_HDR) $(B)/libinputhost.a
	@mkdir -p $(@D)
	$(CC) $(TFLAGS) $(CFLAGS) $< $(B)/libinputhost.a $(LDLIBS) -o $@

# th-run <dir> <names...>: run each test binary, print its verdict lines, then one summary line; fail on FAIL/XPASS
define th-run
	rc=0; for t in $(2); do $(1)/$$t > $(1)/$$t.log 2>&1 || rc=1; \
	  grep -E '^(PASS|FAIL|SKIP|XFAIL|XPASS) ' $(1)/$$t.log; done; \
	  cat $(addprefix $(1)/,$(addsuffix .log,$(2))) | awk '/^th-summary/ { for (i = 3; i <= NF; i++) { split($$i, kv, "="); s[kv[1]] += kv[2] } } \
	    END { printf "%s: total=%d pass=%d fail=%d skip=%d xfail=%d xpass=%d\n", "$(3)", s["total"], s["pass"], s["fail"], s["skip"], s["xfail"], s["xpass"] }'; \
	  [ $$rc = 0 ] || { for l in $$(grep -lE '^(FAIL|XPASS) ' $(addprefix $(1)/,$(addsuffix .log,$(2)))); do echo "== $$l"; grep -B2 -A12 -E '^(FAIL|XPASS) ' $$l | head -80; done; \
	                    echo "$(3): FAILED"; }; exit $$rc
endef

test-unit: $(addprefix $(B)/tests/,$(UNIT_TESTS))
	@$(call th-run,$(B)/tests,$(UNIT_TESTS),test-unit)

# T1: tests/traces/*.trace replayed by tests/unit/t_traces.c; trace-update rewrites their .golden files (review the diff)
trace-update: $(B)/tests/t_traces
	@TRACE_UPDATE=1 $(B)/tests/t_traces | grep -E "wrote|FAIL"

SDL3_PREFIX ?= $(HOME)/nxglue-deps/x86_64
HAVE_SDL3 := $(wildcard $(SDL3_PREFIX)/include/SDL3/SDL.h)
SDL_LD := -L$(SDL3_PREFIX)/lib -lSDL3 -Wl,-rpath,$(SDL3_PREFIX)/lib -lpthread -lm

$(B)/sdltests/t_keynames: tests/sdl/t_keynames.c tests/th.h $(CORE_HDR) $(B)/libinputhost.a
	@mkdir -p $(@D)
	$(CC) $(TFLAGS) $(CFLAGS) -I$(SDL3_PREFIX)/include $< $(B)/libinputhost.a $(SDL_LD) -o $@

# ---- the SDL3 back end (src/sdl/: the only folder that includes SDL) and T2 (tests/sdl: dummy video + virtual pads)
SDL_SRC := $(wildcard src/sdl/*.c)
SDL_WNO := -Wno-enum-compare
SDL_OBJ := $(patsubst src/sdl/%.c,$(B)/sdl/%.o,$(SDL_SRC))
$(B)/sdl/%.o: src/sdl/%.c include/sdl/inputhost_sdl.h $(CORE_HDR)
	@mkdir -p $(@D)
	$(CC) $(WFLAGS) $(CFLAGS) $(LIBFLAGS) $(SDL_WNO) -Iinclude -I$(SETDESC_INC) -I$(SDL3_PREFIX)/include -c $< -o $@
$(B)/libinputhost_sdl.a: $(SDL_OBJ)
	@rm -f $@
	ar rcs $@ $^
sdl: $(B)/libinputhost_sdl.a
$(B)/sdltests/t_sdl: tests/sdl/t_sdl.c tests/th.h $(B)/libinputhost_sdl.a $(B)/libinputhost.a
	@mkdir -p $(@D)
	$(CC) $(TFLAGS) $(CFLAGS) -I$(SDL3_PREFIX)/include $< $(B)/libinputhost_sdl.a $(B)/libinputhost.a $(SDL_LD) -o $@
ifeq ($(HAVE_SDL3),)
test-sdl:
	@echo "test-sdl: SKIP: no SDL3 at SDL3_PREFIX=$(SDL3_PREFIX)"
else
test-sdl: $(B)/sdltests/t_sdl $(B)/sdltests/t_keynames
	@$(call th-run,$(B)/sdltests,t_sdl t_keynames,test-sdl)
endif

# ---- checks
# ABI layout: pinned per data model (lp64 here; ABI_MODEL=ilp32 CC="cc -m32" or an llp64 cross compiler adds the others)
ABI_MODEL ?= lp64
$(B)/abi/layout_$(ABI_MODEL): tests/abi/layout.c $(CORE_HDR)
	@mkdir -p $(@D)
	$(CC) $(CSTD) -Iinclude -I$(SETDESC_INC) $< -o $@
abi-check: $(B)/abi/layout_$(ABI_MODEL)
	@$< | diff -u tests/abi/layout_$(ABI_MODEL).txt - && echo "abi-check: $(ABI_MODEL) layout matches tests/abi/layout_$(ABI_MODEL).txt"
abi-update: $(B)/abi/layout_$(ABI_MODEL)
	@$< > tests/abi/layout_$(ABI_MODEL).txt && echo "abi-update: wrote tests/abi/layout_$(ABI_MODEL).txt"
# settings table: src/settings/settings.tsv (the libraries' shared column layout) must equal the code's table
$(B)/settings_dump: tools/settings_dump.c $(B)/libinputhost.a
	@mkdir -p $(@D)
	$(CC) $(CSTD) -Iinclude -I$(SETDESC_INC) $< $(B)/libinputhost.a $(LDLIBS) -o $@
settings-check: $(B)/settings_dump
	@$< | diff -u src/settings/settings.tsv - && echo "settings-check: src/settings/settings.tsv matches the code"
	@sh tools/gen_settings.sh check src/settings/settings.tsv src/core/settings.c
	@sh tools/gen_settings.sh md src/settings/settings.tsv | cmp -s - docs/SETTINGS.md || \
	  { echo "settings-check: docs/SETTINGS.md is stale (make settings-doc)"; exit 1; }
settings-update: $(B)/settings_dump
	@mkdir -p src/settings && $< > src/settings/settings.tsv && echo "settings-update: wrote src/settings/settings.tsv"
settings-doc:
	@mkdir -p docs && sh tools/gen_settings.sh md src/settings/settings.tsv > docs/SETTINGS.md && echo "settings-doc: wrote docs/SETTINGS.md"
seam-check:
	@CC="$(CC)" sh tools/seam_check.sh && CC="$(CC)" sh tools/seam_check.sh --selftest
vendor-check:
	@sh tools/vendor_check.sh

test: test-unit test-sdl seam-check vendor-check abi-check settings-check
	@echo "make test: ok"

clean:
	rm -rf $(B)

.PHONY: example sdl test-sdl abi-check abi-update settings-check trace-update all test test-unit seam-check vendor-check clean

# examples/minimal.c: the library used alone (docs/STANDALONE.md)
example: $(B)/example/minimal
	$(B)/example/minimal
$(B)/example/minimal: examples/minimal.c include/inputhost.h $(B)/libinputhost.a
	@mkdir -p $(@D)
	$(CC) $(CSTD) -Wall -Wextra -Werror -Iinclude -I$(SETDESC_INC) $< $(B)/libinputhost.a -o $@ -lpthread -lm
