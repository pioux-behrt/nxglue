# make test-b2: the B2 contract tests (tests/b2, written from docs/CONTRACTS.md and include/gfxhost_next.h).
# Builds every tests/b2/t_*.c with each compiler in B2_COMPILERS (C11, -Wall -Wextra -Wpedantic -Werror) against
# the library under test, then runs them on lavapipe (CONTRACTS §4). Until B2 / B3 exist the library is
# tests/stub/gfxhost_stub.c, which fails every call, so the run is red by design.
#   B2_LIB=<archive>          the testing build of the library (built with GFXHOST_TESTING); default: the stub
#   B2_LIB_RELEASE=<archive>  a release build (no GFXHOST_TESTING), for t_release; default: the stub without it
#   B2_LDLIBS                 extra libraries for a real build (e.g. -lvulkan -lshaderc_combined -lstdc++ -lm)
#   B2_COMPILERS              default: zig (the toolchain CC; gcc + clang compile-only, B2_HDRCC); NXGLUE_TOOLCHAIN=system:
#                             gcc and clang (clang from PATH or /usr/lib/llvm-18/bin)
#   B2_FILTER=<substring>     run only the tests whose name contains it
#   B2_INTERNAL=1             also the library's own white-box tests (tests/b2lib, against src/api/ internals; make
#                             test-b2-lib sets it): they link gfxhost__* symbols, so never against the stub
# Tests need no GPU: the CI device is lavapipe (VK_ICD_FILENAMES / VK_DRIVER_FILES below); tests named hw_* are
# reported and never run. The Khronos Profiles layer is not needed by any B2 test.
B2_OUT       ?= build/test-b2
B2_CLANG     := $(or $(shell command -v clang 2>/dev/null),$(wildcard /usr/lib/llvm-18/bin/clang))
ifeq ($(NXGLUE_TOOLCHAIN),zig)
B2_COMPILERS ?= zig
B2_HDRCC     ?= gcc $(if $(B2_CLANG),clang)
else
B2_COMPILERS ?= gcc $(if $(B2_CLANG),clang)
B2_HDRCC     ?=
endif
B2_ICD       ?= /usr/share/vulkan/icd.d/lvp_icd.json
B2_CFLAGS    := -std=c11 -Wall -Wextra -Wpedantic -Werror -g -O1 -Iinclude -Itests/util -Ithird_party/xxhash \
                $(DEPINC) -DGFXHOST_TESTING=1
B2_RCFLAGS   := -std=c11 -Wall -Wextra -Wpedantic -Werror -g -O1 -Iinclude $(DEPINC)
B2_HDRS      := include/gfxhost_next.h include/gfxhost_vulkan.h include/gfxhost_testing.h include/gfxhost_util.h include/gfxhost_font.h \
                $(wildcard tests/util/*.h)
B2_SRCS      := $(wildcard tests/b2/t_*.c)
B2_NAMES     := $(basename $(notdir $(B2_SRCS)))
B2_ISRCS     := $(if $(B2_INTERNAL),$(wildcard tests/b2lib/t_*.c))
B2_INAMES    := $(basename $(notdir $(B2_ISRCS)))
B2_LDLIBS    ?=

b2_cc = $(if $(filter clang,$(1)),$(B2_CLANG),$(if $(filter zig,$(1)),$(CC),$(1)))

define B2_RULES
$(B2_OUT)/$(1)/stub.o: tests/stub/gfxhost_stub.c $(B2_HDRS)
	@mkdir -p $$(@D)
	$(call b2_cc,$(1)) $(B2_CFLAGS) -c $$< -o $$@
$(B2_OUT)/$(1)/stub_release.o: tests/stub/gfxhost_stub.c $(B2_HDRS)
	@mkdir -p $$(@D)
	$(call b2_cc,$(1)) $(B2_RCFLAGS) -c $$< -o $$@
$(B2_OUT)/$(1)/%: tests/b2/%.c $(B2_HDRS) $(B2_OUT)/$(1)/stub.o $(B2_OUT)/$(1)/stub_release.o
	@mkdir -p $$(@D)
	$(call b2_cc,$(1)) $(B2_CFLAGS) $$< \
	  $$(if $$(filter t_release,$$*),$$(or $(B2_LIB_RELEASE),$(B2_OUT)/$(1)/stub_release.o),$$(or $(B2_LIB),$(B2_OUT)/$(1)/stub.o)) \
	  -o $$@ -pthread $(B2_LDLIBS)
$(B2_OUT)/$(1)/%: tests/b2lib/%.c $(B2_HDRS) $(wildcard src/api/*.h src/device/*.h)
	@mkdir -p $$(@D)
	$(call b2_cc,$(1)) $(B2_CFLAGS) -Isrc/api $$< $(B2_LIB) -o $$@ -pthread $(B2_LDLIBS)
endef
$(foreach c,$(B2_COMPILERS),$(eval $(call B2_RULES,$(c))))

B2_BINS := $(foreach c,$(B2_COMPILERS),$(addprefix $(B2_OUT)/$(c)/,$(B2_NAMES) $(B2_INAMES)))

test-b2-build: $(B2_BINS)

test-b2: $(B2_BINS)
	@VK_ICD_FILENAMES=$(B2_ICD) VK_DRIVER_FILES=$(B2_ICD) B2_DATA=tests/data \
	  sh tests/b2/run.sh "$(B2_FILTER)" $(B2_BINS)

.PHONY: test-b2 test-b2-build

# the consumer header check under zig: each B2 test compiled (not linked) by gcc and clang, C11 -Wpedantic -Werror
B2_HDR_STAMPS := $(foreach c,$(B2_HDRCC),$(B2_OUT)/hdr-$(c).ok)
$(B2_OUT)/hdr-%.ok: $(B2_SRCS) $(B2_ISRCS) $(B2_HDRS)
	@mkdir -p $(@D)
	@for f in $(B2_SRCS) $(B2_ISRCS); do $(call b2_cc,$*) $(B2_CFLAGS) -Isrc/api -c $$f -o /dev/null || exit 1; done
	@touch $@
test-b2-build test-b2: $(B2_HDR_STAMPS)
