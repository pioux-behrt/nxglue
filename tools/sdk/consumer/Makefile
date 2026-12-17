# tools/sdk/consumer: build the smoke consumer against an SDK bundle the way a port does. SPDX-License-Identifier: MIT
#   make -C tools/sdk/consumer NXGLUE_SDK=<bundle> DEPS=<prefix> B=<out dir> [EXTRA_CFLAGS=...]
NXGLUE_USE := rt-bridge gfx-host imgui port-config
include $(NXGLUE_SDK)/mk/nxglue.mk
B ?= build
CC ?= clang
$(B)/consumer: $(B)/consumer.o $(NXGLUE_LIB_FILES)
	$(CC) -fuse-ld=lld -o $@ $(B)/consumer.o $(NXGLUE_LIBS) $(NXGLUE_GUARD_LDFLAGS) -lpthread -lm
$(B)/consumer.o: consumer.c
	@mkdir -p $(B)
	$(CC) -std=c11 -O1 $(NXGLUE_GUARD_CFLAGS) $(NXGLUE_SDK_DEFS) $(NXGLUE_CFLAGS) $(NXGLUE_RT_INC) $(NXGLUE_PORT_CONFIG_INC) \
	  -I$(NXGLUE_INCDIR)/audio-host $(if $(DEPS),-I$(DEPS)/include) $(EXTRA_CFLAGS) -c $< -o $@
	clang++ -std=c++17 -fsyntax-only -x c++ $(NXGLUE_IMGUI_INC) $(if $(DEPS),-I$(DEPS)/include) -include imgui.h -include imgui_impl_vulkan.h /dev/null
sdk-guard: $(B)/consumer
