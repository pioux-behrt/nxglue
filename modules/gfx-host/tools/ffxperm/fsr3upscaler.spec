# ffxperm spec: the FSR 3.1.4 upscaler permutations gfx-host uses (upscaler_fsr3.cpp; owner 11-29 fsr31-1129).
# Regenerate: tools/ffxperm/gen.sh (never make). make ffxperm-check checks the headers against MANIFEST.
# Which keys (ffx_fsr3upscaler.cpp getPipelinePermutationFlags with gfx-host's context flags):
#  - LANCZOS (the LUT): the SDK takes it on devices with a 32..64 subgroup size range (AMD), the reference elsewhere: both.
#  - HDR 0 (the game image is LDR or read raw), low-res motion vectors 1 (render size), jittered vectors 0 (no jitter
#    cancellation flag), inverted depth per the port's profile: both. Sharpening: the accumulate pass only, both.
# Variants: the Vulkan backend reports shader model 5.1, so the SDK never asks for wave64 (stubs); with shaderFloat16
# (required by the device fact) the SDK takes the 16-bit blob for accumulate, autogen reactive, prepare reactivity and
# shading change, and the 32-bit one for the other six passes (its accessor ignores the flag there; t_core_fsr3perm).
root ../../third_party/fidelityfx-fsr3/sdk
out ../../third_party/fidelityfx-fsr3/gfxhost/permutations
include include/FidelityFX/gpu
include include/FidelityFX/gpu/fsr3upscaler
define FFX_GPU=1
define FFX_GLSL=1
define FFX_FSR3UPSCALER_OPTION_UPSAMPLE_SAMPLERS_USE_DATA_HALF=0
define FFX_FSR3UPSCALER_OPTION_ACCUMULATE_SAMPLERS_USE_DATA_HALF=0
define FFX_FSR3UPSCALER_OPTION_REPROJECT_SAMPLERS_USE_DATA_HALF=1
define FFX_FSR3UPSCALER_OPTION_POSTPROCESSLOCKSTATUS_SAMPLERS_USE_DATA_HALF=0
define FFX_FSR3UPSCALER_OPTION_UPSAMPLE_USE_LANCZOS_TYPE=2
option FFX_FSR3UPSCALER_OPTION_REPROJECT_USE_LANCZOS_TYPE 0,1
option FFX_FSR3UPSCALER_OPTION_HDR_COLOR_INPUT 0
option FFX_FSR3UPSCALER_OPTION_LOW_RESOLUTION_MOTION_VECTORS 1
option FFX_FSR3UPSCALER_OPTION_JITTERED_MOTION_VECTORS 0
option FFX_FSR3UPSCALER_OPTION_INVERTED_DEPTH 0,1
option FFX_FSR3UPSCALER_OPTION_APPLY_SHARPENING 0
shader src/backends/vk/shaders/fsr3upscaler/ffx_fsr3upscaler_accumulate_pass.glsl 16bit FFX_FSR3UPSCALER_OPTION_APPLY_SHARPENING=0,1
shader src/backends/vk/shaders/fsr3upscaler/ffx_fsr3upscaler_autogen_reactive_pass.glsl 16bit
shader src/backends/vk/shaders/fsr3upscaler/ffx_fsr3upscaler_debug_view_pass.glsl 32bit
shader src/backends/vk/shaders/fsr3upscaler/ffx_fsr3upscaler_luma_instability_pass.glsl 32bit
shader src/backends/vk/shaders/fsr3upscaler/ffx_fsr3upscaler_luma_pyramid_pass.glsl 32bit
shader src/backends/vk/shaders/fsr3upscaler/ffx_fsr3upscaler_prepare_inputs_pass.glsl 32bit
shader src/backends/vk/shaders/fsr3upscaler/ffx_fsr3upscaler_prepare_reactivity_pass.glsl 16bit
shader src/backends/vk/shaders/fsr3upscaler/ffx_fsr3upscaler_rcas_pass.glsl 32bit
shader src/backends/vk/shaders/fsr3upscaler/ffx_fsr3upscaler_shading_change_pass.glsl 16bit
shader src/backends/vk/shaders/fsr3upscaler/ffx_fsr3upscaler_shading_change_pyramid_pass.glsl 32bit
stub ffx_fsr3upscaler_accumulate_pass -
stub ffx_fsr3upscaler_accumulate_pass _wave64
stub ffx_fsr3upscaler_accumulate_pass _wave64_16bit
stub ffx_fsr3upscaler_autogen_reactive_pass -
stub ffx_fsr3upscaler_autogen_reactive_pass _wave64
stub ffx_fsr3upscaler_autogen_reactive_pass _wave64_16bit
stub ffx_fsr3upscaler_debug_view_pass _16bit
stub ffx_fsr3upscaler_debug_view_pass _wave64
stub ffx_fsr3upscaler_debug_view_pass _wave64_16bit
stub ffx_fsr3upscaler_luma_instability_pass _16bit
stub ffx_fsr3upscaler_luma_instability_pass _wave64
stub ffx_fsr3upscaler_luma_instability_pass _wave64_16bit
stub ffx_fsr3upscaler_luma_pyramid_pass _16bit
stub ffx_fsr3upscaler_luma_pyramid_pass _wave64
stub ffx_fsr3upscaler_luma_pyramid_pass _wave64_16bit
stub ffx_fsr3upscaler_prepare_inputs_pass _16bit
stub ffx_fsr3upscaler_prepare_inputs_pass _wave64
stub ffx_fsr3upscaler_prepare_inputs_pass _wave64_16bit
stub ffx_fsr3upscaler_prepare_reactivity_pass -
stub ffx_fsr3upscaler_prepare_reactivity_pass _wave64
stub ffx_fsr3upscaler_prepare_reactivity_pass _wave64_16bit
stub ffx_fsr3upscaler_rcas_pass _16bit
stub ffx_fsr3upscaler_rcas_pass _wave64
stub ffx_fsr3upscaler_rcas_pass _wave64_16bit
stub ffx_fsr3upscaler_shading_change_pass -
stub ffx_fsr3upscaler_shading_change_pass _wave64
stub ffx_fsr3upscaler_shading_change_pass _wave64_16bit
stub ffx_fsr3upscaler_shading_change_pyramid_pass _16bit
stub ffx_fsr3upscaler_shading_change_pyramid_pass _wave64
stub ffx_fsr3upscaler_shading_change_pyramid_pass _wave64_16bit
