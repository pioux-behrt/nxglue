#!/bin/sh
# make abi-layout: regenerate tests/abi/layout_lp64.h and layout_ilp32.h from clang's record layouts. Do this only
# for an intended ABI change, and bump NXGLUE_ABI (include/nxglue_abi.h) / GFXHOST_PLUGIN_ABI with it (abi-check enforces that when
# ABI_BASE is set). OUT=<dir> writes the two files there instead (abi-check uses it to compare).
set -eu
out=${OUT:-tests/abi}
clang=$(command -v clang 2>/dev/null || echo /usr/lib/llvm-18/bin/clang)
inc=$(mktemp -d); vk=${VKINC:-/usr/include}; ln -s "$vk/vulkan" "$inc/vulkan"; [ -d "$vk/vk_video" ] && ln -s "$vk/vk_video" "$inc/vk_video"
python3 tools/gen_abi_layout.py "$clang" lp64 "$out/layout_lp64.h" --target=x86_64-linux-gnu -I"$inc"
python3 tools/gen_abi_layout.py "$clang" ilp32 "$out/layout_ilp32.h" --target=armv7a-linux-gnueabihf \
    --sysroot=/usr/arm-linux-gnueabihf -isystem /usr/arm-linux-gnueabihf/include -I"$inc"
rm -rf "$inc"
