// gfx-host internal: the translator (src/nvn/maxwell/) inside the B2 library. The same
// source the stage-A core compiles is built a second time with this header forced in front of it (-include): every
// global of translate.c gets the library's internal prefix, so the copy in libgfxhost_b2*.a never meets the core's
// copy in the testing archive's bridge, and the release archive exports no unprefixed name (symcheck, nm-check).
// The translator's host services go to src/api/xlat_host.c: its setting lookups (GFXHOST_*) answer from the
// library's translator options (never from the environment, §5), and its stderr progress lines are dropped.
// xlat.c includes it too, before shader.h, to see the same names.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdio.h>

#define maxwell_translate gfxhost__mx_translate
#define maxwell_free gfxhost__mx_free
#define maxwell_disassemble gfxhost__mx_disassemble
#define maxwell_gmem_base gfxhost__mx_gmem_base
#define maxwell_gmem_size gfxhost__mx_gmem_size
#define maxwell_gmem_chunk_shift gfxhost__mx_gmem_chunk_shift
#define maxwell_gmem_chunks gfxhost__mx_gmem_chunks
#define maxwell_gmem_lazy gfxhost__mx_gmem_lazy
#define maxwell_gmem_fs_miss gfxhost__mx_gmem_fs_miss
#define maxwell_glsl_stack_vars gfxhost__mx_glsl_stack_vars
#define maxwell_glsl_structured gfxhost__mx_glsl_structured
#define maxwell_glsl_push gfxhost__mx_glsl_push
// (LAS Recomp 856103b) the GPU's min / max / clamp for fmin / fmax / saturate: off in the library's copy, as in the stage-A
// core (opt-in there; no device-policy row yet)
#define maxwell_glsl_fast_minmax gfxhost__mx_glsl_fast_minmax
#define maxwell_glsl_i2f_rne gfxhost__mx_glsl_i2f_rne   // (exec.c: GFXHOST_I2F_RNE; xlat: default off)
#define maxwell_glsl_quad_deriv gfxhost__mx_glsl_quad_deriv   // (xlat.c: the NXGLUE_DEBUG_FEATURE=quad_deriv policy)
#define maxwell_glsl_depth_fragz gfxhost__mx_glsl_depth_fragz   // (exec.c: NXGLUE_DEBUG_FEATURE=fs_depth_fragz; xlat: default on)
#define maxwell_depth_fragz_dropped gfxhost__mx_depth_fragz_dropped
#define maxwell_glsl_gather_nudge_bits gfxhost__mx_glsl_gather_nudge_bits   // (xlat.c: the NXGLUE_DEBUG_FEATURE=gather_nudge policy)
#define maxwell_subgroup_lane_stages gfxhost__mx_subgroup_lane_stages   // (exec.c: the stages with subgroups, for SR_LANEID)
#define maxwell_subgroup_shuffle_stages gfxhost__mx_subgroup_shuffle_stages   // (exec.c: the stages with subgroup shuffles, for SHFL)
#define maxwell_subgroup_quad_stages gfxhost__mx_subgroup_quad_stages   // (none here: the B2 translator keeps the quad xors as subgroup shuffles)
#define maxwell_const_data gfxhost__mx_const_data
#define maxwell_const_size gfxhost__mx_const_size
#define maxwell_push_base gfxhost__mx_push_base
#define maxwell_push_cap gfxhost__mx_push_cap
#define maxwell_gmem_mirror gfxhost__mx_gmem_mirror
#define maxwell_gmem_ssbo gfxhost__mx_gmem_ssbo
#define maxwell_dbg_code gfxhost__mx_dbg_code
#define maxwell_dbg_pc gfxhost__mx_dbg_pc
#define maxwell_dbg_reg gfxhost__mx_dbg_reg
#define maxwell_dbg_vs gfxhost__mx_dbg_vs
// the CB_ROWS device-policy default: the library copy keeps its own (0); the core copy is set by vulkan/device.c
#define gfxhost__mx_cb_rows_default gfxhost__xlat_mx_cb_rows_default
// the scaled-store classifier and its off switch (shader.h): the core names are already prefixed, so the library copy
// takes its own
#define gfxhost__mx_no_scaled_stores gfxhost__xlat_mx_no_scaled_stores
#define gfxhost__mx_sust_reg_class gfxhost__xlat_mx_sust_reg_class
#define gfxhost__mx_sust_reg_class_global gfxhost__xlat_mx_sust_reg_class_global
#define gfxhost__mx_sust_reg_class_at gfxhost__xlat_mx_sust_reg_class_at
// (later translator switches: off / their defaults in the library until a device-policy row sets them)
#define maxwell_cs_shared_bytes gfxhost__mx_cs_shared_bytes
#define maxwell_cs_shared_max gfxhost__mx_cs_shared_max
#define maxwell_storage_images gfxhost__mx_storage_images
#define maxwell_subgroup_vote_stages gfxhost__mx_subgroup_vote_stages
#define maxwell_vertex_stores gfxhost__mx_vertex_stores
#define maxwell_pool_textures gfxhost__mx_pool_textures
#define maxwell_vs_uint_outs gfxhost__mx_vs_uint_outs
#define maxwell_xfb gfxhost__mx_xfb
// host.h's service table and the core globals its inline helpers name: xlat_host.c defines the table
#define gfxhost__host gfxhost__xlat_host
#define gfxhost__heap gfxhost__xlat_heap
#define gfxhost__fatal gfxhost__xlat_fatal
#define gfxhost__lz4_decompress gfxhost__xlat_lz4_decompress
// the translator's fprintf: into a file as before (the disassembly); stderr (its progress lines) is dropped
int gfxhost__xlat_fprintf(FILE *f, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
#define fprintf gfxhost__xlat_fprintf
