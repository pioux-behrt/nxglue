# tools/ir-hooks: a tiny harness that drives the generic stand-in hooks together (sys-host irs seam + input-host
# port actions; the gfx-host HUD layers are drawn by gfx-host's own test). SPDX-License-Identifier: MIT
#   make -C tools/ir-hooks test   builds sys-host and input-host (their own makes), links them, runs the scenario
CC ?= cc
B ?= build
M := ../../modules
all: $(B)/ir_hooks
$(B)/ir_hooks: ir_hooks.c FORCE
	$(MAKE) -C $(M)/sys-host all
	$(MAKE) -C $(M)/input-host all
	@mkdir -p $(B)
	$(CC) -std=c11 -Wall -Wextra -Werror -Wno-missing-field-initializers -D_GNU_SOURCE -I$(M)/sys-host/include -I$(M)/input-host/include ir_hooks.c \
	    $(M)/input-host/build/libinputhost.a $(M)/sys-host/build/libsyshost.a -lpthread -lm -o $@
test: $(B)/ir_hooks
	$(B)/ir_hooks
FORCE:
.PHONY: all test FORCE
