# mk/sdkbind.mk (guest-lifter, CONTRACTS r19): a port's SDK row binding. SPDX-License-Identifier: MIT
# A port states `sdk_bind = <families|auto>` (and optionally `sdk_bind_deny`) in guestlifter.profile and adds
#     include $(NXGLUE_SDK)/mk/sdkbind.mk        (after mk/nxglue.mk with NXGLUE_USE guest-lifter)
#     GEN_OBJ += $(GUESTLIFTER_SDKBIND_OBJ)      (the plan + thunks, one object next to the generated code)
# (B, the build dir, and GUESTLIFTER_PROFILE are read when this file is included: set them before it.) Nothing else: no setenv, no tool path, no profile copy. With `sdk_bind` unset or `off` this file adds no rule and
# GUESTLIFTER_SDKBIND_OBJ is empty (the build is unchanged).
#   GUESTLIFTER_SDKBIND          the sdkbind output folder (default $(B)/sdkbind.local; local files: names and addresses of
#                                the user's dump, never committed). guestlifter.mk feeds its hle-<module>.txt to the generator.
#   GUESTLIFTER_SDKBIND_KEEP     1 = dual build (sdkbind --keep; guestlifter.mk adds --hle-keep)
#   GUESTLIFTER_SDKBIND_TOOL     the bundle's prebuilt tool ($(NXGLUE_SDKBIND))
#   GUESTLIFTER_SDKBIND_OBJ      $(B)/obj/sdkbind/thunks.o (compiled with GUESTLIFTER_SDKBIND_CFLAGS, default: the port's
#                                GENFLAGS, else $(GUESTLIFTER_CFLAGS) + the core/rt include dirs)
# `make gen` runs sdkbind before the generator (guestlifter-gen depends on thunks.c); the report's bound / refused lines are
# echoed, and the runtime logs each bound row with SDKBIND_LOG=1 (core/rt CONTRACTS 9). A refused family is not an error.
ifndef GUESTLIFTER_PROFILE
$(error sdkbind.mk: include mk/nxglue.mk (NXGLUE_USE with guest-lifter) first: GUESTLIFTER_PROFILE is not set)
endif
GL_SDKBIND_KEY ?= $(call GL_GET,sdk_bind)
GUESTLIFTER_SDKBIND_OBJ :=
ifneq ($(filter-out off,$(strip $(GL_SDKBIND_KEY))),)
GUESTLIFTER_SDKBIND         := $(abspath $(or $(B),build))/sdkbind.local
GUESTLIFTER_SDKBIND_SRCS    := $(GUESTLIFTER_SDKBIND)/thunks.c
GUESTLIFTER_SDKBIND_KEEP    ?= 0
GUESTLIFTER_SDKBIND_TOOL    ?= $(NXGLUE_SDKBIND)
GUESTLIFTER_SDKBIND_CFLAGS  ?= $(if $(GENFLAGS),$(GENFLAGS),$(NXGLUE_GEN_CSTD) -fno-strict-aliasing -fvisibility=hidden $(GUESTLIFTER_CFLAGS) $(NXGLUE_RT_INC))
GUESTLIFTER_SDKBIND_OBJ     := $(or $(B),build)/obj/sdkbind/thunks.o
ifeq ($(wildcard $(GUESTLIFTER_SDKBIND_TOOL)),)
$(error sdkbind.mk: sdk_bind = $(GL_SDKBIND_KEY) but $(GUESTLIFTER_SDKBIND_TOOL) (the bundle's sdkbind) is missing)
endif
$(GUESTLIFTER_SDKBIND)/thunks.c: $(GUESTLIFTER_SDKBIND_TOOL) $(GUESTLIFTER_PROFILE)
	@mkdir -p $(GUESTLIFTER_SDKBIND)
	$(GUESTLIFTER_SDKBIND_TOOL) --profile $(GUESTLIFTER_PROFILE) --exefs $(GL_EXEFS) --out $(GUESTLIFTER_SDKBIND)$(if $(filter 1,$(GUESTLIFTER_SDKBIND_KEEP)), --keep)
	@grep -E "bound|refused" $(GUESTLIFTER_SDKBIND)/report.txt | grep -v "not selected" | head -40 || true
guestlifter-gen: $(GUESTLIFTER_SDKBIND)/thunks.c
$(GUESTLIFTER_SDKBIND_OBJ): $(GUESTLIFTER_SDKBIND)/thunks.c
	@mkdir -p $(dir $@)
	$(or $(NXGLUE_CC),$(CC)) $(GUESTLIFTER_SDKBIND_CFLAGS) $(NXGLUE_GUARD_CFLAGS) -c $< -o $@
endif
