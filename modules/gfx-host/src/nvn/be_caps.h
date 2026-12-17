// SPDX-License-Identifier: MIT
// be_caps.h: what the renderer backend can do on the device it runs on, in backend-neutral terms (backend split
// stage 3, research/nvn-backend-design-20261127.md sections 4 and 7). Filled once at device init by the device layer
// (src/device/policy.c gfxhost__be_caps_vk, from what device creation enabled); read through be_caps() (be.h). No
// graphics-API type, no vendor or driver name: a later front asks for the best kind or mode a backend reports, and a
// profile value that needs one the device lacks gets the profile's fallback or a loud refusal, never a port name.
// Stage 3 fills it; no reader uses it yet (stages 8, 11, 12 move the readers here).
#pragma once
#include <stdbool.h>
#include <stdint.h>

// Guest memory kinds (design section 4): how GPU work reaches guest memory. SHADOW (copies for and from the GPU) is
// always there; the others only where the backend has them on this device.
enum {
    BE_MEM_SHADOW      = 1u << 0,   // copies (for_gpu / from_gpu): every backend
    BE_MEM_IMPORT_HOST = 1u << 1,   // zero-copy from a host pointer (Vulkan: VK_EXT_external_memory_host)
    BE_MEM_IMPORT_FD   = 1u << 2,   // dma-buf / udmabuf / dma-heap import (Linux)
    BE_MEM_PLACED      = 1u << 3,   // driver memory mapped at the guest address (Vulkan: VK_EXT_map_memory_placed)
    BE_MEM_SPARSE      = 1u << 4,   // sparse buffers bound per range
};

// How shaders reach guest memory, per stage (design section 4, the translator's three gmem modes); 0 = NONE
enum {
    BE_GMEM_ONE     = 1u << 0,   // one storage buffer
    BE_GMEM_WINDOWS = 1u << 1,   // N bound storage buffers (windows)
    BE_GMEM_POINTER = 1u << 2,   // GPU addresses in the shader (lazy chunks; Vulkan: buffer device address)
};
enum { BE_STAGE_VS, BE_STAGE_TCS, BE_STAGE_TES, BE_STAGE_GS, BE_STAGE_FS, BE_STAGE_CS, BE_STAGES };

// Pipeline-key fields the backend sets per draw without another pipeline (design section 7, dyn_mask). The Vulkan
// backend: its pipelines' dynamic state list (vulkan/exec_int.h DYN), plus the vertex layout with dynamic vertex input.
enum {
    BE_DYN_VIEWPORT          = 1u << 0,
    BE_DYN_SCISSOR           = 1u << 1,
    BE_DYN_DEPTH_BIAS        = 1u << 2,    // the bias values
    BE_DYN_BLEND_CONSTANTS   = 1u << 3,
    BE_DYN_STENCIL_MASKS     = 1u << 4,    // compare and write masks
    BE_DYN_STENCIL_REF       = 1u << 5,
    BE_DYN_CULL              = 1u << 6,
    BE_DYN_FRONT_FACE        = 1u << 7,
    BE_DYN_TOPOLOGY          = 1u << 8,    // within its class (points / lines / triangles / patches)
    BE_DYN_DEPTH_TEST        = 1u << 9,
    BE_DYN_DEPTH_WRITE       = 1u << 10,
    BE_DYN_DEPTH_COMPARE     = 1u << 11,
    BE_DYN_STENCIL_TEST      = 1u << 12,
    BE_DYN_STENCIL_OP        = 1u << 13,
    BE_DYN_DEPTH_BIAS_ENABLE = 1u << 14,
    BE_DYN_PRIMITIVE_RESTART = 1u << 15,
    BE_DYN_VERTEX_INPUT      = 1u << 16,   // the vertex layout (attribute formats, strides)
};

typedef struct BeCaps {
    bool filled;                       // set at device init; before it every field is 0
    uint32_t mem_kinds;                // BE_MEM_*: the kinds enabled on this device
    uint8_t shader_gmem[BE_STAGES];    // BE_GMEM_* per stage: the modes shaders of that stage may use
    uint8_t shader_gmem_write;         // bit (1 << BE_STAGE_*): that stage may also store to guest memory
    uint32_t dyn_mask;                 // BE_DYN_*
    bool xfb;                          // transform feedback
    uint32_t xfb_buffers;              // ... buffers it may bind at once (at most 4)
    bool bindless;                     // pool-indexed textures and samplers (Tier C pool lookups) enabled
    bool bindless_update_after_bind;   // ... the pool tables may be written while submitted work uses them
    // clip facts
    bool fb_origin_upper_left;         // framebuffer row 0 is the top one (Vulkan, D3D, Metal; GL: false)
    bool depth_minus_one_native;       // clip z in [-1, 1] (NVN's depth mode) without a vertex-stage remap
    uint32_t clip_distances;           // clip distances a vertex-stage shader may write (0: none)
} BeCaps;
