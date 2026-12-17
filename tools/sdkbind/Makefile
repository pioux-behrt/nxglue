# tools/sdkbind: the SDK bind plan of a port's build (README.md). SPDX-License-Identifier: MIT
#   make         build/sdkbind (links the libraries' tables: sys-host and audio-host archives, built on demand)
#   make test    tests/test_sdkbind.sh: fixture NSOs, a fake table, sys-host's real rows through the thunks
CC ?= cc
CFLAGS ?= -O2 -g
B ?= build
NXGLUE_DIR ?= ../..
SYSHOST := $(NXGLUE_DIR)/modules/sys-host
AUDIOHOST := $(NXGLUE_DIR)/modules/audio-host
AH_A := $(AUDIOHOST)/build/libaudiohost.a $(AUDIOHOST)/build/libaudiohost_core.a
WFLAGS := -std=c11 -Wall -Wextra -Wpedantic -Werror -Wno-format-truncation -D_POSIX_C_SOURCE=200809L
INC := -I. -I$(B) -I$(SYSHOST)/include -I$(AUDIOHOST)/include
SRC := sdkbind.c nso_read.c thunk_gen.c
HDR := $(B)/sdkdiff_rt.inc sdkbind.h $(SYSHOST)/include/nx_sdk_row.h $(SYSHOST)/include/syshost_sdk.h

all: $(B)/sdkbind
# the mode-F harness (sb_jpegw.h + sdkdiff_rt.c) as a C string, emitted into the thunks of a dual build
$(B)/sdkdiff_rt.inc: sb_jpegw.h sdkdiff_rt.c
	@mkdir -p $(@D)
	{ echo 'static const char *const SDKDIFF_RT[] = {'; sed -e 's/\\/\\\\/g' -e 's/"/\\"/g' -e 's/^/"/' -e 's/$$/\\n",/' $^; echo '0};'; } > $@
$(SYSHOST)/build/libsyshost.a: FORCE
	$(MAKE) -C $(SYSHOST)
$(AUDIOHOST)/build/libaudiohost.a: FORCE
	$(MAKE) -C $(AUDIOHOST) build/libaudiohost.a build/libaudiohost_core.a
$(B)/sdkbind: $(SRC) tables.c $(HDR) $(SYSHOST)/build/libsyshost.a $(AUDIOHOST)/build/libaudiohost.a
	@mkdir -p $(@D)
	$(CC) $(WFLAGS) $(CFLAGS) $(INC) $(SRC) tables.c $(SYSHOST)/build/libsyshost.a $(AH_A) -lpthread -lm -o $@
$(B)/sdkbind-fake: $(SRC) tests/fake_tables.c $(HDR)
	@mkdir -p $(@D)
	$(CC) $(WFLAGS) $(CFLAGS) $(INC) $(SRC) tests/fake_tables.c -o $@
$(B)/opusgate: opusgate.c
	@mkdir -p $(@D)
	$(CC) -std=c11 -Wall -Wextra -Werror $(CFLAGS) opusgate.c -o $@
test: $(B)/sdkbind $(B)/sdkbind-fake $(B)/opusgate
	@sh tests/test_sdkbind.sh $(B)
	@sh tests/test_mk.sh $(B)
clean:
	rm -rf $(B)
FORCE:
.PHONY: all test clean FORCE
