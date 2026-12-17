# audio-host. SPDX-License-Identifier: MIT
include $(dir $(lastword $(MAKEFILE_LIST)))../../shared/toolchain.mk   # zig cc + gnu23 / c++23 (shared/toolchain.mk)
#   make            build/libaudiohost_core.a (core + null / hash / legacy outputs + libopus: no threads, no device)
#                   build/libaudiohost.a (the front: audren:u, audout:u, hwopus; the POSIX clock). Link both, front first.
#   make test       unit tests (tests/unit, fakes only: no game, no device) + seam, settings, nm and abi checks
#   make seam-check / settings-check / nm-check / abi-check
CC ?= cc
CFLAGS ?= -O2 -g
B ?= build
# -ffp-contract=off: one PCM hash on x86-64 and AArch64 (design Q8: no fused multiply-add in the mixer)
WFLAGS := $(CSTD) -Wall -Wextra -Wpedantic -Werror -ffp-contract=off
GIT_REV := $(shell git rev-parse --short=12 HEAD 2>/dev/null || echo unknown)
LIBFLAGS := -fvisibility=hidden -fPIC

CORE_SRC := $(wildcard src/core/*.c)
SDK_SRC := $(wildcard src/sdk/*.c)
OUT_SRC := src/back/null.c src/back/hash.c src/back/legacy.c src/back/policy.c src/back/profile.c src/back/display_sink.c
CLOCK_SRC := src/back/clock_posix.c
FRONT_SRC := $(wildcard src/front/*.c src/front/svc/*.c)
CORE_OBJ := $(patsubst src/%.c,$(B)/%.o,$(CORE_SRC))
OUT_OBJ := $(patsubst src/%.c,$(B)/%.o,$(OUT_SRC))
CLOCK_OBJ := $(patsubst src/%.c,$(B)/%.o,$(CLOCK_SRC))
FRONT_OBJ := $(patsubst src/%.c,$(B)/%.o,$(FRONT_SRC))
SDK_OBJ := $(patsubst src/%.c,$(B)/%.o,$(SDK_SRC))
# The seams (CONTRACTS section 2): core sees its own folder and include/audiohost_core.h; back sees its own folder and
# include/audiohost_out.h; front sees include/ and src/core (it drives the graph). No other module's header anywhere.
CORE_INC := -Isrc/core -Iinclude -isystem third_party/opus/include
OUT_INC := -Isrc/back -Iinclude -I$(B)/gen
FRONT_INC := -Iinclude -Isrc/front

# ---- libopus (BSD-3-Clause, third_party/opus: the 1.5.2 release C sources without demos, tests, DNN and SIMD variants;
# THIRD_PARTY.md), the one Opus codec of audio-host: the hardware-decoder service (src/front/svc/hwopus.c) and the SDK
# rows (src/sdk/codec.c) both decode through src/core/codec_opus.c. A plain C fixed-point build
# (third_party/opus-config/config.h): the console SDK's libopus is a fixed-point C build, and the fixed-point decoders
# of 1.1.3 to 1.5.2 give the same PCM (CONTRACTS 8). Its symbols are hidden (-fvisibility=hidden, OPUS_EXPORT empty),
# so a program that also loads a shared libopus keeps the two apart.
OPUS_DIR := third_party/opus
mkvar = $(shell awk -v v=$(2) 'BEGIN{c=0} { if (c || $$1 == v) { c = 1; for (i = 1; i <= NF; i++) if ($$i != v && $$i != "=" && $$i != "\\") print $$i; if ($$NF != "\\") c = 0 } }' $(OPUS_DIR)/$(1))
OPUS_SRC := $(call mkvar,celt_sources.mk,CELT_SOURCES) $(call mkvar,silk_sources.mk,SILK_SOURCES) \
            $(call mkvar,silk_sources.mk,SILK_SOURCES_FIXED) $(call mkvar,opus_sources.mk,OPUS_SOURCES)
OPUS_OBJ := $(patsubst %.c,$(B)/opus/%.o,$(OPUS_SRC))
OPUS_CFLAGS := -std=gnu99 -w -fvisibility=hidden -fPIC -DHAVE_CONFIG_H -DOPUS_EXPORT= -Ithird_party/opus-config \
               -I$(OPUS_DIR) -I$(OPUS_DIR)/include -I$(OPUS_DIR)/celt -I$(OPUS_DIR)/silk -I$(OPUS_DIR)/silk/fixed -I$(OPUS_DIR)/src
$(B)/opus/%.o: $(OPUS_DIR)/%.c third_party/opus-config/config.h
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(OPUS_CFLAGS) -c $< -o $@
$(B)/sdk/%.o: src/sdk/%.c include/audiohost_sdk.h include/nx_sdk_row.h $(CORE_HDRS)
	@mkdir -p $(@D)
	$(CC) $(WFLAGS) $(CFLAGS) $(LIBFLAGS) -Iinclude -Isrc/core -c $< -o $@

all: $(B)/libaudiohost_core.a $(B)/libaudiohost.a $(B)/objects.txt $(if $(HAVE_SDL3),$(B)/libaudiohost_sdl.a)

# ---- the profile table (src/back/profiles.tsv) compiled in: one C initializer per row (11 columns)
$(B)/gen/profiles.inc: src/back/profiles.tsv tools/profiles_inc.awk
	@mkdir -p $(@D)
	@awk -F'\t' -f tools/profiles_inc.awk $< > $@.tmp && mv $@.tmp $@
$(B)/back/profile.o: $(B)/gen/profiles.inc

# ---- the SDL3 back end (src/sdl: the only folder that includes SDL) -> libaudiohost_sdl.a. SDL3_PREFIX = SDL3
# headers (+ libSDL3 for its tests and tools/ahplay); without SDL3 headers the archive and its tests are skipped.
SDL3_PREFIX ?= $(HOME)/nxglue-deps/x86_64
HAVE_SDL3 := $(wildcard $(SDL3_PREFIX)/include/SDL3/SDL.h)
SDL_OBJ := $(B)/sdl/sdl3.o
$(B)/sdl/%.o: src/sdl/%.c include/audiohost_out.h include/audiohost_out_sdl.h
	@mkdir -p $(@D)
	$(CC) $(WFLAGS) $(CFLAGS) $(LIBFLAGS) -Iinclude -I$(SDL3_PREFIX)/include -c $< -o $@
$(B)/libaudiohost_sdl.a: $(SDL_OBJ)
	@rm -f $@
	ar rcs $@ $^

CORE_HDRS := include/audiohost_core.h $(wildcard src/core/*.h)
$(B)/core/%.o: src/core/%.c $(CORE_HDRS)
	@mkdir -p $(@D)
	$(CC) $(WFLAGS) $(CFLAGS) $(LIBFLAGS) $(CORE_INC) -c $< -o $@
$(B)/back/%.o: src/back/%.c include/audiohost_out.h src/back/out_internal.h
	@mkdir -p $(@D)
	$(CC) $(WFLAGS) $(CFLAGS) $(LIBFLAGS) $(OUT_INC) -c $< -o $@
$(B)/front/%.o: src/front/%.c include/audiohost.h include/audiohost_out.h $(CORE_HDRS) src/front/front_internal.h
	@mkdir -p $(@D)
	$(CC) $(WFLAGS) $(CFLAGS) $(LIBFLAGS) $(FRONT_INC) -DAUDIOHOST_GIT_REV='"$(GIT_REV)"' -c $< -o $@
$(B)/libaudiohost_core.a: $(CORE_OBJ) $(OUT_OBJ) $(OPUS_OBJ)
	@rm -f $@
	ar rcs $@ $^
$(B)/libaudiohost.a: $(FRONT_OBJ) $(SDK_OBJ) $(CLOCK_OBJ)
	@rm -f $@
	ar rcs $@ $^
# the object files, for a library that bundles audio-host into its own archive during the staging window (some
# basenames repeat, so a bundler appends with ar q, never replaces)
$(B)/objects.txt: $(B)/libaudiohost_core.a $(B)/libaudiohost.a
	@echo $(abspath $(FRONT_OBJ) $(SDK_OBJ) $(CLOCK_OBJ) $(CORE_OBJ) $(OUT_OBJ) $(OPUS_OBJ)) > $@

# ---- tests
UNIT_TESTS := $(patsubst tests/unit/%.c,%,$(wildcard tests/unit/t_*.c))
TEST_HDRS := tests/th.h tests/fake/fake.h include/audiohost.h include/audiohost_out.h include/audiohost_core.h include/audiohost_sdk.h \
             $(wildcard src/core/*.h src/front/*.h)
TFLAGS := $(CSTD) -Wall -Wextra -Werror -D_GNU_SOURCE -ffp-contract=off -Iinclude -Isrc/front -Isrc/core -Isrc/back -Itests/fake \
          -isystem third_party/opus/include
$(B)/tests/%: tests/unit/%.c tests/fake/fake.c $(TEST_HDRS) $(B)/libaudiohost.a $(B)/libaudiohost_core.a
	@mkdir -p $(@D)
	$(CC) $(TFLAGS) $(CFLAGS) $< tests/fake/fake.c $(B)/libaudiohost.a $(B)/libaudiohost_core.a -lpthread -lm -o $@
test-unit: $(addprefix $(B)/tests/,$(UNIT_TESTS))
	@rc=0; for t in $(UNIT_TESTS); do $(B)/tests/$$t > $(B)/tests/$$t.log 2>&1 || rc=1; \
	  grep -E '^(PASS|FAIL|SKIP|XFAIL|XPASS) ' $(B)/tests/$$t.log; done; \
	  cat $(B)/tests/*.log | awk '/^th-summary/ { for (i = 3; i <= NF; i++) { split($$i, kv, "="); s[kv[1]] += kv[2] } } \
	    END { printf "test-unit: total=%d pass=%d fail=%d skip=%d xfail=%d xpass=%d\n", s["total"], s["pass"], s["fail"], s["skip"], s["xfail"], s["xpass"] }'; \
	  [ $$rc = 0 ] || { for l in $$(grep -lE '^(FAIL|XPASS) ' $(B)/tests/*.log); do echo "== $$l"; head -60 $$l; done; \
	                    echo "test-unit: FAILED"; }; exit $$rc

# the SDL3 back end on SDL's dummy driver (no device, no sound): tests/sdl
SDL_LD := -L$(SDL3_PREFIX)/lib -lSDL3 -Wl,-rpath,$(SDL3_PREFIX)/lib -lpthread -lm
$(B)/tests/t_sdl: tests/sdl/t_sdl.c $(B)/libaudiohost_sdl.a $(B)/libaudiohost_core.a $(TEST_HDRS)
	@mkdir -p $(@D)
	$(CC) $(TFLAGS) $(CFLAGS) -I$(SDL3_PREFIX)/include $< $(B)/libaudiohost_sdl.a $(B)/libaudiohost_core.a $(SDL_LD) -o $@
ifeq ($(HAVE_SDL3),)
test-sdl:
	@echo "test-sdl: SKIP: no SDL3 at SDL3_PREFIX=$(SDL3_PREFIX)"
else
test-sdl: $(B)/tests/t_sdl
	@SDL_AUDIO_DRIVER=dummy $(B)/tests/t_sdl > $(B)/tests/t_sdl.log 2>&1; rc=$$?; grep -E '^(PASS|FAIL|SKIP) ' $(B)/tests/t_sdl.log; \
	  [ $$rc = 0 ] || { head -40 $(B)/tests/t_sdl.log; exit 1; }
endif
# the G3 tool: a tone through the library output on the SDL3 back end; prints the calibration, the queue and the
# underruns it saw (tools/ahplay.c). AHPLAY_LD: how to link SDL3 (a board build gives its own).
AHPLAY_LD ?= $(SDL_LD)
$(B)/ahplay: tools/ahplay.c $(B)/libaudiohost_sdl.a $(B)/libaudiohost.a $(B)/libaudiohost_core.a
	$(CC) $(CSTD) -Wall -Wextra -Werror -D_GNU_SOURCE $(CFLAGS) -Iinclude -I$(SDL3_PREFIX)/include $< $(B)/libaudiohost_sdl.a $(B)/libaudiohost.a $(B)/libaudiohost_core.a $(AHPLAY_LD) -o $@

# the c++filt lint of the SDK rows (CONTRACTS 8): the demangled parameter list must give each row's sig
$(B)/tests/sdk_dump: tests/sdk/sdk_dump.c include/audiohost_sdk.h include/nx_sdk_row.h $(B)/libaudiohost.a $(B)/libaudiohost_core.a
	@mkdir -p $(@D)
	$(CC) $(WFLAGS) -Iinclude $(CFLAGS) $< $(B)/libaudiohost.a $(B)/libaudiohost_core.a -lpthread -lm -o $@
sdk-lint: $(B)/tests/sdk_dump
	@sh tests/sdk_lint.sh $(B)/tests/sdk_dump

test: test-unit test-sdl sdk-lint seam-check settings-check nm-check abi-check vendor-check
	@echo "make test: ok"

# ---- checks
# The seams, per layer (tools/seam_check.sh): each file compiles with only its layer's include path; no word of the
# layer's deny list; and nothing anywhere in the module names the service library it is embedded by (calls go one way).
seam-check: $(B)/gen/profiles.inc
	@CC="$(CC)" sh tools/seam_check.sh core src/core "-Isrc/core -Iinclude -isystem third_party/opus/include" tools/deny-words-core.txt
	@CC="$(CC)" sh tools/seam_check.sh back src/back "-Isrc/back -Iinclude -I$(B)/gen" tools/deny-words-back.txt
	@$(if $(HAVE_SDL3),CC="$(CC)" sh tools/seam_check.sh back src/sdl "-Iinclude -I$(SDL3_PREFIX)/include" tools/deny-words-back.txt,echo "seam-check: src/sdl skipped (no SDL3 headers)")
	@CC="$(CC)" sh tools/seam_check.sh front src/front "-Iinclude -Isrc/front" tools/deny-words-front.txt
	@CC="$(CC)" sh tools/seam_check.sh front src/sdk "-Iinclude -Isrc/core" tools/deny-words-front.txt
	@CC="$(CC)" sh tools/seam_check.sh --selftest
	@sh tools/seam_check.sh --one-way include src tests tools Makefile
# the settings table (src/settings/settings.tsv, the one settings format of the module tables): its format,
# and every AUDIOHOST_<X> / NXGLUE_<X> name the sources read is a row, every row is read (tools/gen_settings.sh check)
SETTINGS_SRC := $(filter-out %/nxglue_debug.h,$(wildcard src/*/*.c src/*/*.h src/*/*/*.c src/*/*/*.h))
settings-check:
	@sh tools/gen_settings.sh check src/settings/settings.tsv $(SETTINGS_SRC)
# the archives' undefined symbols: the core archive needs libc / libm only (no threads), no archive needs another module
nm-check: all
	@sh tools/nm_check.sh $(B)/libaudiohost_core.a $(B)/libaudiohost.a $(if $(HAVE_SDL3),$(B)/libaudiohost_sdl.a)
abi-check: all
	@$(CC) $(CSTD) -Wall -Werror -Iinclude tests/abi/abi_check.c $(B)/libaudiohost.a $(B)/libaudiohost_core.a -lpthread -lm -o $(B)/abi_check && $(B)/abi_check

# files vendored byte-identical from elsewhere in the framework (tests/th.h): tools/vendored.sha256
vendor-check:
	@sha256sum -c --quiet tools/vendored.sha256 && echo "vendor-check: vendored file(s) match tools/vendored.sha256" || \
	  { echo "vendor-check: a vendored file differs from its recorded hash (copy the origin's bytes)"; exit 1; }

clean:
	rm -rf $(B)

.PHONY: all test test-sdl test-unit sdk-lint seam-check settings-check nm-check abi-check vendor-check clean
