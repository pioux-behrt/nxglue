// SPDX-License-Identifier: MIT
// pcache_tag.h: the tag of the saved pipeline cache (cache/vk_pipelines.bin.tag, device.c) and of the pipeline
// binaries' folder, and the size cap that resets them.
// The tag is the driver's identity only: the GPU's name, vendor and device id, the driver version and the driver's
// pipelineCacheUUID. It held this build's id and the translator's too, so every rebuild of a port (a new build id)
// threw the whole cache away, although the driver keys each entry by the shader modules and the state it was made
// from: a changed translation is a new key, never a stale hit. The cost was a cold stage entry after every update,
// worst on libmali, which has no driver disk cache of its own.
// Entries of shaders no build makes any more now stay, so a file over the cap (NXGLUE_DEBUG_TUNE=pipeline_cache_max_mb) starts
// a new one. Header-only: tests/core/t_core_pcachetag.c builds it alone.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define PCACHE_TAG_FORMAT 2     // (1: build id + translator id + SPIR-V cache version + this; any change starts new caches)
#define PCACHE_MAX_MB_DEFAULT 0   // no cap; NXGLUE_DEBUG_TUNE=pipeline_cache_max_mb=<MB> sets one

static inline void pcache_tag_fmt(char *out, size_t n, const char *gpu_name, uint32_t vendor, uint32_t device,
                                  uint32_t driver_version, const uint8_t uuid[16]) {
    char hex[33];
    for (int i = 0; i < 16; i++) snprintf(hex + 2 * i, 3, "%02x", uuid[i]);
    snprintf(out, n, "pipeline cache tag %d | %s, vendor %x device %x, driver %u, cache %s", PCACHE_TAG_FORMAT,
             gpu_name ? gpu_name : "?", vendor, device, driver_version, hex);
}

// true: a cache of `bytes` is over the cap (cap_mb <= 0: no cap)
static inline bool pcache_over_cap(uint64_t bytes, long cap_mb) {
    return cap_mb > 0 && bytes > (uint64_t)cap_mb * 1048576u;
}
