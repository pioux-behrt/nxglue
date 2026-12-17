# guest-lifter: library checks. SPDX-License-Identifier: MIT
#   make check                 MANIFEST.sha256 matches the files (a change updates its hash in the same commit)
#   make test                  check + profile tests + vendor/check.sh, mk, weak-hook, a32 runtime (tests/a32rt) tests +
#                              test-native + golden32 (glgen a32) + fn-difftest (lifted references; the NCE arms need
#                              --nce-table, not in glgen yet) + fn-difftest32 + the oracle self-test. Every generator run is
#                              glgen; the Python generator (guestlifter/, gen.py, gen32.py) was deleted 11-25. The .py files left
#                              are test drivers that run glgen and import no generator code (owner 11-25)
#   make test-native           the generator tests on glgen, no Python: tests/test_glgen.sh (goldens, preempt, patch goto, hle
#                              keep, on the committed fixture NSOs tests/fixtures/nso/) + build/glgen-unit (tests/glgen_unit.cpp:
#                              jtemu, by-element lifts) + test-t0
#   make test-t0               T0, the native-reference block oracle (tests/t0, docs/oracle.md): the committed vectors (blocks an
#                              AArch64 CPU ran natively, tests/t0/record.sh) lifted by `glgen lift-block`, x86 -O1/-O0 and
#                              aarch64 (native or qemu-aarch64), mem and lazy forms; planted bugs must be caught. No Python.
#   make test-oracles          the exactness oracles in their gate form, no Python generator (S0, research/lift-overhead-20261127.md 4):
#                              T0 + T1 (fn-difftest --oracle native on glgen, incl. the masked relaxation self-test) + difftest32
#                              (glgen a32), each with its case floor; a skipped host or arm is a FAIL (T0_NO_SKIP, --no-skip).
#                              RELAX="lr=host ..." adds the masked relaxation twins of those keys (glgen profile --relax-masks)
#   make difftest [DIFFTEST_ARGS=...]   the fn-difftest alone (GL_EXPERIMENT="--flag ..." adds +exp arms)
#   make difftest32 [DIFFTEST_ARGS=...] the A32 fn-difftest: glgen a32 output vs the AArch32 CPU (qemu-arm here; a board
#                              with DT_RUNNER_ARM=tests/difftest/remote-run.sh DT_REMOTE=root@board)
#   make idiff LIFT_B=<lifter> [IDIFF_ARCH=a64|a32] [IDIFF_ARGS=...]   per instruction, this tree's lifter vs lifter B
#                              (the lift-one protocol, glgen lift-one; tests/oracle/idiff.py)
#   make oracle GEN_B=<generator> [ORACLE=all] [ORACLE_ARGS=...]   the behaviour oracle, generator A (this tree) vs B:
#                              difftest + decisions; ORACLE_ARGS="--ports game-a,game-b --site <site script>" adds whole-module
#                              runs (docs/oracle.md). `make test` runs tests/test_oracle.sh (A vs A passes, a broken generator fails)
#   make bless                 re-bless the goldens (an intended generated-C change)
#   make contract-check PORT=<port tree> [PORT_INC=-I...]   compile the guestlifter_rt.h implementation (dispatch + fnprof +
#                              the A32 layer: guest-kind neutral, r21) with hooks.h against the port's runtime headers (an
#                              A64 or an A32 port), then this library's include/guestlifter, a32/ and rt/a32/
#   make glgen GLGEN_ARCH=x86_64|aarch64 [GLGEN_OS=linux|windows|android]   build/glgen-<arch>[-<os>]/glgen/glgen + .tgz: the
#                              shipped C++ generator (modules/guest-lifter/glgen; zig c++, libc++ static, linux = glibc 2.35
#                              floor; tools/gamebuild/glgen/build.sh)
#   make glgen-cpp             build/glgen-cpp, the C++ generator with this host's compiler (modules/guest-lifter/glgen; make gen runs glgen).
#                              Its oracle is glgen itself: tools/glgen-corpus.sh runs a base and a tip glgen over the
#                              fixtures and the local port corpus and compares every output file (make glgen-corpus).
#                              make gen-cpp-cmp: tools/gen-cpp-cmp.sh selftest + fixtures against the retired gen.py
#   make gamebuild             build/gamebuild, the standalone game code builder (tools/gamebuild, CONTRACTS r7/r8);
#                              GB_CC=zig cc -target aarch64-linux-gnu.2.17 for a board builder (static-free, old glibc)
#   make builder BUILDER_ARCH=x86_64|aarch64 [BUILDER_OS=linux|windows|android]   build/builder-<arch>[-<os>]/ + .tgz
#                              (windows: .zip): the on-device builder kit a release ships per OS (zig + glgen (linux) +
#                              bin/gamebuild + licenses + VERSION, android + sysroot/; boards: ports/.nxbuilder/;
#                              tools/gamebuild/builder.sh; GLGEN_DIR=<make glgen out> reuses a glgen build of this tree)
#   make proof PORT=<port tree> PROFILE=<profile> BASE=<old gen dir> OUT=<new, absent gen dir> [ARCH=aarch64]
#                              regenerate the port through guest-lifter, then tools/regen-diff.sh BASE OUT
# PY: python for the test drivers (difftest*.py, test_golden32.py, tools/oracle; capstone for idiff); no generator code
PY ?= $(firstword $(wildcard $(HOME)/nounicorn/venv-nouc/bin/python) python3)

.PHONY: test-oracles test-t0 golden golden-info check test test-native bless contract-check proof profile-test difftest difftest32 idiff gamebuild glgen builder oracle glgen-cpp gen-cpp-cmp glgen-corpus glgen32-cpp gen-cpp-cmp32
GB_CC ?= cc
GB_CFLAGS ?= -O2 -Wall -Wextra -Wno-unused-parameter -Wno-format-truncation -std=c11
gamebuild: build/gamebuild
GLGEN_ARCH ?= $(shell uname -m)
GLGEN_OS ?= linux
glgen:
	bash tools/gamebuild/glgen/build.sh $(GLGEN_ARCH) build/glgen-$(GLGEN_ARCH)$(if $(filter-out linux,$(GLGEN_OS)),-$(GLGEN_OS)) $(GLGEN_OS)
BUILDER_ARCH ?= $(shell uname -m)
BUILDER_OS ?= linux
builder:
	bash tools/gamebuild/builder.sh $(BUILDER_ARCH) build/builder-$(BUILDER_ARCH)$(if $(filter-out linux,$(BUILDER_OS)),-$(BUILDER_OS)) $(BUILDER_OS)
# GB_OS: the OS file linked with it (tools/gamebuild/gbos_<os>.c: posix, win)
GB_OS ?= posix
build/gamebuild: tools/gamebuild/gamebuild.c tools/gamebuild/gbos_$(GB_OS).c tools/gamebuild/gbos.h tools/gamebuild/sha256.h tools/gamebuild/cpuprobe.h
	@mkdir -p build
	$(GB_CC) $(GB_CFLAGS) -o $@ tools/gamebuild/gamebuild.c tools/gamebuild/gbos_$(GB_OS).c
CXX ?= c++
# glgen lives in modules/guest-lifter/glgen (glgen-home, owner 11-22); it includes sha256.h from tools/gamebuild/ (-I)
GLGEN_DIR ?= glgen
GLGEN_CXXFLAGS ?= -std=c++2b -O2 -Wall -Wextra -Wno-unused-parameter -pthread -Itools/gamebuild
glgen-cpp: build/glgen-cpp
# the generator's sources: GLGEN_DIR and its layer folders (ir/ a64/ emit/: glgen rewrite, design 1.1)
GLGEN_SRCS = $(wildcard $(GLGEN_DIR)/*.cpp $(GLGEN_DIR)/*/*.cpp)
# one binary: GLGEN_DIR/*.cpp + */*.cpp (layer folders and a32) (glgen a32) + the vendored capstone 5.0.9 ARM disassembler
# (GLGEN_DIR/third_party/capstone, BSD-3-Clause; vfp32 decodes VFP/NEON with it, as gen32.py's capstone binding does)
GLGEN_CS := $(GLGEN_DIR)/third_party/capstone
GLGEN_CS_SRCS := $(wildcard $(GLGEN_CS)/*.c $(GLGEN_CS)/arch/ARM/*.c)
CC ?= cc
build/capstone/%.o: $(GLGEN_CS)/%.c
	@mkdir -p $(dir $@)
	$(CC) -O2 -w -DCAPSTONE_HAS_ARM -DCAPSTONE_USE_SYS_DYN_MEM -I$(GLGEN_CS)/include -I$(GLGEN_CS) -c $< -o $@
GLGEN_CS_OBJS := $(patsubst $(GLGEN_CS)/%.c,build/capstone/%.o,$(GLGEN_CS_SRCS))
# LLVM's demangler with the GNU-text patches (glgen/demangle.cpp includes it; third_party/llvm-demangle/README.md)
GLGEN_DMG_HDRS := $(wildcard $(GLGEN_DIR)/third_party/llvm-demangle/*.h $(GLGEN_DIR)/third_party/llvm-demangle/*.def)
build/glgen-cpp: $(GLGEN_SRCS) $(wildcard $(GLGEN_DIR)/*.hpp $(GLGEN_DIR)/*/*.hpp) $(GLGEN_DMG_HDRS) tools/gamebuild/sha256.h $(GLGEN_CS_OBJS)
	@mkdir -p build
	$(CXX) $(GLGEN_CXXFLAGS) -I$(GLGEN_CS)/include -o $@ $(GLGEN_SRCS) $(GLGEN_CS_OBJS)
# build/glgen-asan: the same sources with ASan + UBSan (tools/glgen-corpus.sh build/glgen-cpp build/glgen-asan ...: any
# sanitizer report stops the run with a non-zero rc, which the corpus reports as a difference)
build/glgen-asan: $(GLGEN_SRCS) $(wildcard $(GLGEN_DIR)/*.hpp $(GLGEN_DIR)/*/*.hpp) $(GLGEN_DMG_HDRS) tools/gamebuild/sha256.h $(GLGEN_CS_OBJS)
	@mkdir -p build
	$(CXX) $(GLGEN_CXXFLAGS) -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -I$(GLGEN_CS)/include -o $@ $(GLGEN_SRCS) $(GLGEN_CS_OBJS)
# A32 (P4): glgen a32 is in build/glgen-cpp; glgen32-cpp stays as the old target name for the cmp harness
glgen32-cpp: build/glgen-cpp
gen-cpp-cmp32: build/glgen-cpp
	PY=$(PY) bash tools/gen-cpp-cmp32.sh selftest
	PY=$(PY) bash tools/gen-cpp-cmp32.sh fixtures
gen-cpp-cmp: build/glgen-cpp
	PY=$(PY) bash tools/gen-cpp-cmp.sh selftest
	PY=$(PY) bash tools/gen-cpp-cmp.sh fixtures
	bash tools/gen-cpp-cmp.sh demangle
# glgen-corpus [GLGEN_BASE=<glgen>] [GLGEN_CORPUS=<manifest>]: tip (build/glgen-cpp) against GLGEN_BASE (default: the same
# binary, which still checks --jobs 1 = --jobs 8 and the harness) on the fixtures in every form, plus the manifest's modules
glgen-corpus: build/glgen-cpp
	bash tools/glgen-corpus.sh $(or $(GLGEN_BASE),build/glgen-cpp) build/glgen-cpp build/glgen-corpus $(GLGEN_CORPUS)
# test-native: the generator's tests without Python (glgen rewrite step 2)
# (the A64 layer folders; a32/ is glgen a32, which needs the capstone objects, and has its own cmp harness)
GLGEN_UNIT_SUB = $(filter-out $(GLGEN_DIR)/a32/%,$(wildcard $(GLGEN_DIR)/*/*.cpp))
build/glgen-unit: tests/glgen_unit.cpp $(GLGEN_DIR)/jtemu.cpp $(GLGEN_DIR)/lifter.cpp $(GLGEN_DIR)/reglocal.cpp $(GLGEN_DIR)/simd_c.cpp $(GLGEN_UNIT_SUB) $(wildcard $(GLGEN_DIR)/*.hpp $(GLGEN_DIR)/*/*.hpp)
	@mkdir -p build
	$(CXX) $(GLGEN_CXXFLAGS) -I$(GLGEN_DIR) -o $@ tests/glgen_unit.cpp $(GLGEN_DIR)/jtemu.cpp $(GLGEN_DIR)/lifter.cpp $(GLGEN_DIR)/reglocal.cpp $(GLGEN_DIR)/simd_c.cpp $(GLGEN_UNIT_SUB)
# build/glgen-unit-shim: the same with GLGEN_EXPECTED_SHIM=1 (expected.hpp's own class, as a library without
# std::expected builds it, e.g. libstdc++ 11)
build/glgen-unit-shim: tests/glgen_unit.cpp $(GLGEN_DIR)/jtemu.cpp $(GLGEN_DIR)/lifter.cpp $(GLGEN_DIR)/reglocal.cpp $(GLGEN_DIR)/simd_c.cpp $(GLGEN_UNIT_SUB) $(wildcard $(GLGEN_DIR)/*.hpp $(GLGEN_DIR)/*/*.hpp)
	@mkdir -p build
	$(CXX) $(GLGEN_CXXFLAGS) -DGLGEN_EXPECTED_SHIM=1 -I$(GLGEN_DIR) -o $@ tests/glgen_unit.cpp $(GLGEN_DIR)/jtemu.cpp $(GLGEN_DIR)/lifter.cpp $(GLGEN_DIR)/reglocal.cpp $(GLGEN_DIR)/simd_c.cpp $(GLGEN_UNIT_SUB)
test-native: build/glgen-cpp build/glgen-unit build/glgen-unit-shim
	build/glgen-unit
	build/glgen-unit-shim
	sh tests/test_glgen.sh build/glgen-cpp
	sh tests/test_demangle.sh build/glgen-cpp
	sh tests/t0/test_t0.sh build/glgen-cpp
test-t0: build/glgen-cpp
	sh tests/t0/test_t0.sh build/glgen-cpp
SAMPLER_CC ?= cc
FPCR_CC ?= clang
check:
	@grep -v '^#' MANIFEST.sha256 | awk '{print $$1 "  " $$2}' | sha256sum -c --quiet && \
	  echo "check: $$(grep -vc '^#' MANIFEST.sha256) manifest file(s) match"
	@sh tests/sampler/test_sampler.sh quick $(SAMPLER_CC)
	@sh tests/test_dispatch_ic.sh
	@sh tests/oracle/test_idiff_harness.sh
	@CC=$(FPCR_CC) sh tests/fpcr/test_fpcr.sh quick

test: check profile-test gamebuild test-native
	sh tests/test_gamebuild.sh
	sh tests/test_crypto_flags.sh
	sh tests/test_vendor.sh
	sh tests/test_profile_rev.sh
	sh tests/test_mk.sh
	sh tests/test_regendiff.sh
	sh tests/test_weak.sh
	sh tests/test_override.sh
	sh tests/test_dispatch_ic.sh
	sh tests/test_coldcc.sh
	sh tests/test_lse.sh
	sh tests/sampler/test_sampler.sh $(SAMPLER_CC)
	CC=$(FPCR_CC) sh tests/fpcr/test_fpcr.sh
	sh tests/a32rt/test_a32rt.sh
	$(PY) tests/test_golden32.py --glgen $(CURDIR)/build/glgen-cpp
	$(PY) tests/difftest/difftest.py --py $(PY) --oracle native --gen-a $(CURDIR)/build/glgen-cpp
	GLGEN=$(CURDIR)/build/glgen-cpp $(PY) tests/difftest/difftest32.py --py $(PY)
	sh tests/test_oracle.sh $(PY)

ORACLE ?= all
oracle: build/glgen-cpp
	@test -n "$(GEN_B)" || { echo "make oracle: give GEN_B=<guest-lifter tree, .py or command>"; exit 2; }
	$(PY) tools/oracle $(ORACLE) --py $(PY) --gen-b "$(GEN_B)" $(ORACLE_ARGS)

test-oracles: build/glgen-cpp
	T0_NO_SKIP=1 sh tests/t0/test_t0.sh build/glgen-cpp
	$(PY) tests/difftest/difftest.py --py $(PY) --oracle native --gen-a $(CURDIR)/build/glgen-cpp --no-skip $(foreach k,$(RELAX),--relax $(k))
	GLGEN=$(CURDIR)/build/glgen-cpp $(PY) tests/difftest/difftest32.py --py $(PY) --no-skip

difftest:
	$(PY) tests/difftest/difftest.py --py $(PY) $(DIFFTEST_ARGS)

difftest32: build/glgen-cpp
	$(PY) tests/difftest/difftest32.py --py $(PY) $(DIFFTEST_ARGS)

idiff:
	@test -n "$(LIFT_B)" || { echo "make idiff: give LIFT_B=<guest-lifter tree, .py or lift-one command>"; exit 2; }
	$(PY) tests/oracle/idiff.py --py $(PY) --arch $(or $(IDIFF_ARCH),a64) --lift-b "$(LIFT_B)" $(IDIFF_ARGS)

profile-test: build/glgen-cpp
	@sh tests/test_profile_cpp.sh $(CURDIR)/build/glgen-cpp $(if $(PROFILE_BLESS),--bless)
	@echo "profile-test: ok"

# golden generated-C tests alone. golden = strict (change detector); golden-info = a diff is informational (use when the
# ORACLE tier, tools/oracle all, passed: behaviour is the gate, byte-identity is not; then re-bless with make bless).
golden: build/glgen-cpp
	sh tests/test_glgen.sh build/glgen-cpp
	$(PY) tests/test_golden32.py --py $(PY)
golden-info: build/glgen-cpp
	-sh tests/test_glgen.sh build/glgen-cpp
	$(PY) tests/test_golden32.py --py $(PY) --informational

bless: build/glgen-cpp
	sh tests/test_glgen.sh build/glgen-cpp --bless
	$(PY) tests/test_golden32.py --py $(PY) --bless

contract-check:
	@test -n "$(PORT)" || { echo "PORT=<port tree>"; exit 2; }
	@printf '#define GUESTLIFTER_RT_IMPLEMENTATION\n#include "guestlifter_rt.h"\n' | \
	  clang -x c -fsyntax-only -Wno-format -I$(PORT)/runtime -Iinclude/guestlifter -Iinclude/guestlifter/a32 -Iinclude/guestlifter/rt/a32 $(PORT_INC) - || exit 1
	@echo "contract-check: the guestlifter_rt.h implementation (dispatch + fnprof + the A32 layer) compiles with hooks.h against $(PORT)/runtime"

proof:
	@test -n "$(PORT)" -a -n "$(PROFILE)" -a -n "$(BASE)" -a -n "$(OUT)" || { echo "PORT= PROFILE= BASE= OUT= [ARCH=]"; exit 2; }
	@test ! -e "$(OUT)" || { echo "proof: $(OUT) exists; give a new folder"; exit 1; }
	$(MAKE) --no-print-directory -C $(PORT) -f $(CURDIR)/mk/guestlifter.mk guestlifter-gen GUESTLIFTER_ROOT=$(CURDIR) \
	  GUESTLIFTER_PROFILE=$(abspath $(PROFILE)) GUESTLIFTER_GEN=$(OUT) $(if $(ARCH),ARCH=$(ARCH))
	sh tools/regen-diff.sh $(BASE) $(OUT)
