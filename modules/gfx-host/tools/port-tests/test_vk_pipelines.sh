#!/bin/sh
# GPU test of the Vulkan shader path (test_vk_pipelines.c): fuzzed Maxwell programs -> GLSL -> the backend's
# compile/reflection/layouts -> real pipelines on the device, under the validation layer if present.
# Needs a Vulkan device, shaderc, vk_mem_alloc.h (DEPS=<prefix> as for the library build).
# usage: tools/port-tests/test_vk_pipelines.sh [count] [seed]
set -e
cd "$(dirname "$0")/../.."
exec make port-test-vk PT_COUNT="${1:-2000}" PT_SEED="${2:-1}" ${DEPS:+DEPS=$DEPS}
