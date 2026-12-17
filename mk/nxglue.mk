# mk/nxglue.mk: what a port includes to use nxglue. SPDX-License-Identifier: MIT
#   NXGLUE_DIR := <path to this repo>          (or leave it: the directory above this file)
#   NXGLUE_USE := core binders gfx-host sys-host input-host guest-lifter   (any subset; the order does not matter)
#   include $(NXGLUE_DIR)/mk/nxglue.mk
# Gives: NXGLUE_CFLAGS (the -I list), NXGLUE_LIBS (the archives, in link order), NXGLUE_PIN_DIRS (the dirs a pin
# check compares). Each module is at $(NXGLUE_DIR)/modules/<m>; there are no per-module dir variables.
NXGLUE_DIR ?= $(patsubst %/mk/,%,$(dir $(lastword $(MAKEFILE_LIST))))
include $(NXGLUE_DIR)/shared/toolchain.mk   # the compiler choice (zig cc, gnu23 / c++23)
NXGLUE_USE ?= core
NXGLUE_KNOWN := core binders gfx-host sys-host input-host guest-lifter rt rt-bridge port
# port: the port entry (core/port, libnxglue_port.a: the library main() and its defaults; CONTRACTS core/port); it adds rt-bridge, gfx-host, sys-host and input-host, and guest-lifter (lib-rename S2L F8)
NXGLUE_USE := $(sort $(NXGLUE_USE) $(if $(filter port,$(NXGLUE_USE)),rt-bridge gfx-host sys-host input-host guest-lifter))
# rt / rt-bridge: the runtime core (core/rt, RESERVED until its first cut): rt adds core; rt-bridge adds sys-host + input-host
NXGLUE_USE := $(sort $(NXGLUE_USE) $(if $(filter rt rt-bridge,$(NXGLUE_USE)),core rt) $(if $(filter rt-bridge,$(NXGLUE_USE)),sys-host input-host))
$(foreach u,$(NXGLUE_USE),$(if $(filter $(u),$(NXGLUE_KNOWN)),,$(error nxglue.mk: unknown NXGLUE_USE entry '$(u)' (known: $(NXGLUE_KNOWN)))))

NXGLUE_CORE_DIR ?= $(NXGLUE_DIR)/core
AUDIOHOST_DIR   ?= $(NXGLUE_DIR)/modules/audio-host
NXGLUE_ARCH     ?= $(shell uname -m)

# settings_desc.h + setdesc_conformance.h: ONE copy, shared/settings (framework CONTRACTS.md 5); every part whose public
# headers include it carries the dir (git grep -l settings_desc.h -- "*.h": binders, gfx-host, sys-host, input-host, port, rt)
NXGLUE_INC_settings     := -I$(NXGLUE_DIR)/shared/settings
NXGLUE_INC_core         := -I$(NXGLUE_CORE_DIR)/include -I$(NXGLUE_CORE_DIR)/binders $(NXGLUE_INC_settings)
NXGLUE_INC_binders      := -I$(NXGLUE_CORE_DIR)/binders -I$(NXGLUE_CORE_DIR)/include $(NXGLUE_INC_settings)
NXGLUE_INC_gfx-host     := -I$(NXGLUE_DIR)/modules/gfx-host/include $(NXGLUE_INC_settings)
NXGLUE_INC_sys-host     := -I$(NXGLUE_DIR)/modules/sys-host/include $(NXGLUE_INC_settings)
NXGLUE_INC_input-host   := -I$(NXGLUE_DIR)/modules/input-host/include $(NXGLUE_INC_settings)
NXGLUE_INC_guest-lifter := -I$(NXGLUE_DIR)/modules/guest-lifter/include
NXGLUE_INC_rt           := -I$(NXGLUE_CORE_DIR)/rt/include $(NXGLUE_INC_settings)
NXGLUE_INC_rt-bridge    := -I$(NXGLUE_CORE_DIR)/rt/include -I$(AUDIOHOST_DIR)/include $(NXGLUE_INC_settings)   # (nxglue_rt_bridge.h includes audiohost.h, ABI 2)
NXGLUE_INC_port         := -I$(NXGLUE_CORE_DIR)/port/include $(NXGLUE_INC_input-host) $(NXGLUE_INC_settings)   # (nxglue_port_a64_sdk.h includes guest/inputhost_sdk.h)
# default archive paths (each module's own default build dir); a port that builds elsewhere sets NXGLUE_LIB_<name>
NXGLUE_LIB_core       ?= $(NXGLUE_CORE_DIR)/build/libnxglue.a
NXGLUE_LIB_gfx-host   ?= $(NXGLUE_DIR)/modules/gfx-host/build/$(NXGLUE_ARCH)/libgfxhost.a
NXGLUE_LIB_sys-host   ?= $(NXGLUE_DIR)/modules/sys-host/build/libsyshost.a
NXGLUE_LIB_input-host ?= $(NXGLUE_DIR)/modules/input-host/build/libinputhost.a
NXGLUE_LIB_rt         ?= $(NXGLUE_CORE_DIR)/rt/build/libnxglue_rt.a
NXGLUE_LIB_rt-bridge  ?= $(NXGLUE_CORE_DIR)/rt/build/libnxglue_rt_bridge.a
NXGLUE_LIB_port       ?= $(NXGLUE_CORE_DIR)/port/build/libnxglue_port.a
NXGLUE_DIR_core         := core
NXGLUE_DIR_binders      := core/binders
NXGLUE_DIR_gfx-host     := modules/gfx-host
NXGLUE_DIR_sys-host     := modules/sys-host
NXGLUE_DIR_input-host   := modules/input-host
NXGLUE_DIR_guest-lifter := modules/guest-lifter
NXGLUE_DIR_rt           := core/rt
NXGLUE_DIR_rt-bridge    := core/rt
NXGLUE_DIR_port         := core/port

NXGLUE_CFLAGS   := $(sort $(foreach u,$(NXGLUE_USE),$(NXGLUE_INC_$(u))))
NXGLUE_LIBS     := $(foreach u,port rt-bridge rt gfx-host sys-host input-host core,$(if $(filter $(u),$(NXGLUE_USE)),$(NXGLUE_LIB_$(u))))
NXGLUE_PIN_DIRS := $(foreach u,$(NXGLUE_USE),$(NXGLUE_DIR_$(u))) shared

# De-vendoring ("never local copies in ports"): library files that ports used to copy are built from the library tree.
# A port unit uses these instead of its runtime/config/ and third_party/imgui copies (tools/vendor-vs-main.sh lists what still differs).
NXGLUE_PORT_CONFIG_DIR ?= $(NXGLUE_DIR)/core/port/config
NXGLUE_PORT_CONFIG_SRC := $(NXGLUE_PORT_CONFIG_DIR)/config.c
NXGLUE_PORT_CONFIG_INC := -I$(NXGLUE_PORT_CONFIG_DIR) $(NXGLUE_INC_settings)
NXGLUE_IMGUI_DIR       ?= $(NXGLUE_DIR)/modules/gfx-host/third_party/imgui
NXGLUE_SMAA_DIR        ?= $(NXGLUE_DIR)/modules/gfx-host/third_party/smaa
# the menu fonts a port packages (SDK mode: share/nxglue/fonts; the licence texts, NXGLUE_LICENSES_DIR, exist in SDK mode only)
NXGLUE_FONTS_DIR       ?= $(NXGLUE_IMGUI_DIR)/misc/fonts
NXGLUE_GEN_SETTINGS    ?= $(NXGLUE_DIR)/modules/input-host/tools/gen_settings.sh
