// t_core_fsr3perm (FSR 3.1 S1): permutation key selection. For every context gfx-host makes (upscaler_fsr3.cpp: low-res
// vectors, no jitter cancellation, LDR, depth inverted or not) on either device kind the SDK tells apart (a 32..64
// subgroup range: the Lanczos LUT; else the reference), every pass's key, as the SDK's getPipelinePermutationFlags makes
// it (mirrored below), finds a generated blob through the SDK's own accessor, with its resources named. Keys gfx-host
// never makes (HDR) find the empty blob, which upscaler_fsr3.cpp refuses. No GPU.
// SPDX-License-Identifier: MIT
#include <FidelityFX/host/ffx_fsr3upscaler.h>
#include <ffx_shader_blobs.h>
#include "fsr3upscaler/ffx_fsr3upscaler_private.h"
#include <cstdio>
#include <cstring>

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

// (ffx_fsr3upscaler.cpp getPipelinePermutationFlags, SDK v1.1.4, not on Xbox; the Vulkan backend's shader model 5.1
// means force64 is always false there)
static uint32_t flags_for(uint32_t ctx, FfxFsr3UpscalerPass pass, bool fp16, bool force64, bool lut) {
    uint32_t f = 0;
    f |= (ctx & FFX_FSR3UPSCALER_ENABLE_HIGH_DYNAMIC_RANGE) ? FSR3UPSCALER_SHADER_PERMUTATION_HDR_COLOR_INPUT : 0;
    f |= (ctx & FFX_FSR3UPSCALER_ENABLE_DISPLAY_RESOLUTION_MOTION_VECTORS) ? 0 : FSR3UPSCALER_SHADER_PERMUTATION_LOW_RES_MOTION_VECTORS;
    f |= (ctx & FFX_FSR3UPSCALER_ENABLE_MOTION_VECTORS_JITTER_CANCELLATION) ? FSR3UPSCALER_SHADER_PERMUTATION_JITTER_MOTION_VECTORS : 0;
    f |= (ctx & FFX_FSR3UPSCALER_ENABLE_DEPTH_INVERTED) ? FSR3UPSCALER_SHADER_PERMUTATION_DEPTH_INVERTED : 0;
    f |= (pass == FFX_FSR3UPSCALER_PASS_ACCUMULATE_SHARPEN) ? FSR3UPSCALER_SHADER_PERMUTATION_ENABLE_SHARPENING : 0;
    f |= lut ? FSR3UPSCALER_SHADER_PERMUTATION_USE_LANCZOS_TYPE : 0;
    f |= force64 ? FSR3UPSCALER_SHADER_PERMUTATION_FORCE_WAVE64 : 0;
    f |= (fp16 && pass != FFX_FSR3UPSCALER_PASS_RCAS) ? FSR3UPSCALER_SHADER_PERMUTATION_ALLOW_FP16 : 0;
    return f;
}

static const FfxFsr3UpscalerPass kPasses[] = {
    FFX_FSR3UPSCALER_PASS_PREPARE_INPUTS, FFX_FSR3UPSCALER_PASS_LUMA_PYRAMID, FFX_FSR3UPSCALER_PASS_SHADING_CHANGE_PYRAMID,
    FFX_FSR3UPSCALER_PASS_SHADING_CHANGE, FFX_FSR3UPSCALER_PASS_PREPARE_REACTIVITY, FFX_FSR3UPSCALER_PASS_LUMA_INSTABILITY,
    FFX_FSR3UPSCALER_PASS_ACCUMULATE, FFX_FSR3UPSCALER_PASS_ACCUMULATE_SHARPEN, FFX_FSR3UPSCALER_PASS_RCAS,
    FFX_FSR3UPSCALER_PASS_DEBUG_VIEW, FFX_FSR3UPSCALER_PASS_GENERATE_REACTIVE};

static FfxShaderBlob blob_of(FfxFsr3UpscalerPass p, uint32_t opts) {
    FfxShaderBlob b = {};
    CHECK(ffxGetPermutationBlobByIndex(FFX_EFFECT_FSR3UPSCALER, (FfxPass)p, FFX_BIND_COMPUTE_SHADER_STAGE, opts, &b) == FFX_OK);
    return b;
}

int main() {
    int n = 0;
    for (int inv = 0; inv < 2; inv++)
        for (int lut = 0; lut < 2; lut++) {
            uint32_t ctx = FFX_FSR3UPSCALER_ENABLE_AUTO_EXPOSURE | (inv ? FFX_FSR3UPSCALER_ENABLE_DEPTH_INVERTED : 0);
            for (FfxFsr3UpscalerPass p : kPasses) {
                FfxShaderBlob b = blob_of(p, flags_for(ctx, p, true, false, lut));
                CHECK(b.data && b.size > 20 && (b.size % 4) == 0 && ((const uint32_t *)b.data)[0] == 0x07230203u);   // (SPIR-V magic)
                CHECK(b.srvTextureCount + b.uavTextureCount > 0);
                for (uint32_t i = 0; b.data && i < b.srvTextureCount; i++) CHECK(b.boundSRVTextureNames[i] && b.boundSRVTextureNames[i][0] == 'r');
                for (uint32_t i = 0; b.data && i < b.uavTextureCount; i++) CHECK(b.boundUAVTextureNames[i] && b.boundUAVTextureNames[i][0] == 'r');
                for (uint32_t i = 0; b.data && i < b.cbvCount; i++) CHECK(b.boundConstantBufferNames[i] && !strncmp(b.boundConstantBufferNames[i], "cb", 2));
                n++;
            }
            // sharpening: its own blob (the accumulate pass with APPLY_SHARPENING)
            CHECK(blob_of(FFX_FSR3UPSCALER_PASS_ACCUMULATE, flags_for(ctx, FFX_FSR3UPSCALER_PASS_ACCUMULATE, true, false, lut)).data !=
                  blob_of(FFX_FSR3UPSCALER_PASS_ACCUMULATE_SHARPEN, flags_for(ctx, FFX_FSR3UPSCALER_PASS_ACCUMULATE_SHARPEN, true, false, lut)).data);
            // keys gfx-host never makes: empty
            CHECK(!blob_of(FFX_FSR3UPSCALER_PASS_ACCUMULATE, flags_for(ctx | FFX_FSR3UPSCALER_ENABLE_HIGH_DYNAMIC_RANGE, FFX_FSR3UPSCALER_PASS_ACCUMULATE, true, false, lut)).data);
            CHECK(!blob_of(FFX_FSR3UPSCALER_PASS_ACCUMULATE, flags_for(ctx, FFX_FSR3UPSCALER_PASS_ACCUMULATE, true, true, lut)).data);   // (wave64)
            CHECK(!blob_of(FFX_FSR3UPSCALER_PASS_SHADING_CHANGE, flags_for(ctx, FFX_FSR3UPSCALER_PASS_SHADING_CHANGE, false, false, lut)).data);   // (no fp16: a 16-bit pass)
        }
    // depth inverted changes the blob where the pass reads depth
    CHECK(blob_of(FFX_FSR3UPSCALER_PASS_PREPARE_INPUTS, flags_for(FFX_FSR3UPSCALER_ENABLE_DEPTH_INVERTED, FFX_FSR3UPSCALER_PASS_PREPARE_INPUTS, true, false, true)).data !=
          blob_of(FFX_FSR3UPSCALER_PASS_PREPARE_INPUTS, flags_for(0, FFX_FSR3UPSCALER_PASS_PREPARE_INPUTS, true, false, true)).data);
    if (fails) { printf("FAIL t_core_fsr3perm: %d\n", fails); return 1; }
    printf("PASS t_core_fsr3perm (%d pass keys of gfx-host's contexts found generated blobs; HDR, wave64 and 32-bit keys are empty)\n", n);
    return 0;
}
