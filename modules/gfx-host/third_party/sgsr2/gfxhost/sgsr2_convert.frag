#version 320 es

//============================================================================================================
//
//
//                  Copyright (c) 2024, Qualcomm Innovation Center, Inc. All rights reserved.
//                              SPDX-License-Identifier: BSD-3-Clause
//
//============================================================================================================
//
// Snapdragon Game Super Resolution 2, 2-pass fragment variant, convert pass: from
// github.com/quic/snapdragon-gsr d926f074 sgsr/v2/include/glsl_2_pass_fs/sgsr2_convert.fs (BSD-3-Clause, the
// licence in ../LICENSE). gfx-host patch (sgsr2 11-29, third_party/sgsr2/PROVENANCE), every change marked
// "gfx-host": the constants come as push constants (32 bytes; the sizes from the textures) in place of the UBO; the
// inputs at bindings 0, 1; texCoord from gl_FragCoord (the library's fullscreen triangle has no varyings); the
// scene's motion vectors are gfx-host's canonical UV deltas (src/nvn/temporal_math.h: uv_prev - uv_cur, y down), so
// the motion is -2 x the vector and the clip-to-previous-clip reprojection is not needed; a reversed depth is
// flipped to 1 - d after each gather (the upstream min / 1.0 tests then hold).

precision highp float;
precision highp int;

layout(location = 0) out vec4 MotionDepthClipAlphaBuffer;

layout(set = 0, binding = 0) uniform mediump sampler2D InputDepth;     // gfx-host: binding 0 (was 1)
layout(set = 0, binding = 1) uniform mediump sampler2D InputVelocity;  // gfx-host: binding 1 (was 2)

// gfx-host: push constants (exec_present.c / upscaler_sgsr2.c GfxhostSgsr2Push), shared with the upscale pass
layout(push_constant) uniform Push
{
    vec2                 jitterOffset;
    vec2                 scaleRatio;
    float                cameraFovAngleHor;
    float                minLerpContribution;
    float                reset;
    float                depthInverted;
} pc;

struct ParamsT
{
    vec2                 renderSize;
    vec2                 renderSizeRcp;
    float                cameraFovAngleHor;
};
ParamsT params;

void main()
{
    // gfx-host: the sizes from the depth input (render size), texCoord from the pixel
    params.renderSize = vec2(textureSize(InputDepth, 0));
    params.renderSizeRcp = 1.0 / params.renderSize;
    params.cameraFovAngleHor = pc.cameraFovAngleHor;
    highp vec2 texCoord = gl_FragCoord.xy * params.renderSizeRcp;

    uvec2 InputPos = uvec2(texCoord * params.renderSize);
    vec2 gatherCoord = texCoord - vec2(0.5) * params.renderSizeRcp;

    
    // texture gather to find nearest depth
    //      a  b  c  d
    //      e  f  g  h
    //      i  j  k  l
    //      m  n  o  p
    //btmLeft mnji
    //btmRight oplk
    //topLeft  efba
    //topRight ghdc

    vec4 btmLeft = textureGather(InputDepth, gatherCoord, 0);
    vec2 v10 = vec2(params.renderSizeRcp.x * 2.0f, 0.0);
    vec4 btmRight = textureGather(InputDepth,(gatherCoord+v10), 0);
    vec2 v12 = vec2(0.0, params.renderSizeRcp.y * 2.0f);
	vec4 topLeft = textureGather(InputDepth,(gatherCoord+v12), 0);
	vec2 v14 = vec2(params.renderSizeRcp.x * 2.0f, params.renderSizeRcp.y * 2.0f);
	vec4 topRight = textureGather(InputDepth,(gatherCoord+v14), 0);
    if (pc.depthInverted > 0.5)   // gfx-host: reversed depth (near 1) -> near 0, as upstream expects
    {
        btmLeft = 1.0 - btmLeft;
        btmRight = 1.0 - btmRight;
        topLeft = 1.0 - topLeft;
        topRight = 1.0 - topRight;
    }
	float maxC = min(min(min(btmLeft.z,btmRight.w),topLeft.y),topRight.x);
	float btmLeft4 = min(min(min(btmLeft.y,btmLeft.x),btmLeft.z),btmLeft.w);
	float btmLeftMax9 = min(topLeft.x,min(min(maxC,btmLeft4),btmRight.x));

    float depthclip = 0.0;
    if (maxC < 1.0 - 1.0e-05f)
    {
        float btmRight4 = min(min(min(btmRight.y,btmRight.x),btmRight.z),btmRight.w);
        float topLeft4 = min(min(min(topLeft.y,topLeft.x),topLeft.z),topLeft.w);
        float topRight4 = min(min(min(topRight.y,topRight.x),topRight.z),topRight.w);

        float Wdepth = 0.0;
        float Ksep = 1.37e-05f;
        float Kfov = params.cameraFovAngleHor;
        float diagonal_length = length(params.renderSize);
        float Ksep_Kfov_diagonal = Ksep * Kfov * diagonal_length;

		float Depthsep = Ksep_Kfov_diagonal * (1.0 - maxC);
		float EPSILON = 1.19e-07f;
		Wdepth += clamp((Depthsep / (abs(maxC - btmLeft4) + EPSILON)), 0.0, 1.0);
		Wdepth += clamp((Depthsep / (abs(maxC - btmRight4) + EPSILON)), 0.0, 1.0);
		Wdepth += clamp((Depthsep / (abs(maxC - topLeft4) + EPSILON)), 0.0, 1.0);
		Wdepth += clamp((Depthsep / (abs(maxC - topRight4) + EPSILON)), 0.0, 1.0);
        depthclip = clamp(1.0f - Wdepth * 0.25, 0.0, 1.0);
    }

    //refer to ue/fsr2 PostProcessFFX_FSR2ConvertVelocity.usf, and using nearest depth for dilated motion
    // gfx-host: the canonical vector (uv_prev - uv_cur, y down) -> upstream's motion (upscale: PrevUV = uv - 0.5 x
    // motion, y down without REQUEST_NDC_Y_UP); every pixel has one, so no clipToPrevClip reprojection
    vec2 motion = -2.0 * texelFetch(InputVelocity, ivec2(InputPos), 0).xy;
    MotionDepthClipAlphaBuffer = vec4(motion, depthclip, 0.0);

}
