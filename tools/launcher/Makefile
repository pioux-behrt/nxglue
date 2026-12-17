# Launcher helpers. make [CC=aarch64-linux-gnu-gcc] [OUT=dir]  -> OUT/nxtaskset (static), OUT/nxlprobe (the --check probe;
# dlopen()s SDL3 and Vulkan, so it needs neither to build; the SDK bundle builds its own copy in tools/sdk/mksdk.sh)
CC ?= cc
OUT ?= .
all: $(OUT)/nxtaskset $(OUT)/nxlprobe
$(OUT)/nxtaskset: nxtaskset.c
	$(CC) -O2 -Wall -Wextra -static -o $@ $<
$(OUT)/nxlprobe: nxlprobe.c
	$(CC) -O2 -Wall -Wextra -o $@ $< -ldl
clean:
	rm -f $(OUT)/nxtaskset $(OUT)/nxlprobe
.PHONY: all clean
