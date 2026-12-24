// Multi Engine shader library: full-screen passes (renderer features). A full-screen shader
// draws one triangle over its target and reads what the pass hands it:
//
//   set 2, binding 0  Blit Source: the image so far (camera color) or the pass's source texture
//   set 2, binding 1  Scene Depth: the camera depth (1 = near, 0 = far: me_depth.slang)
//
// The camera image is linear: before post-processing HDR and pre-exposed (values above 1 are
// common), after it display-referred 0..1. Effects read meSampleBlitSource() and write
// meOutput(color); meSRGBToLinear / meLinearToSRGB help effects that want a perceptual space.
// Shader graphs with the "Full Screen" material type are built on this file
// (me_fullscreen_main.slang); hand-written effects can include it too (shaders/fullscreen.slang).
#pragma once
#include "me_core.slang"

[[vk::binding(0, 2)]] Sampler2D meBlitSourceTexture;
[[vk::binding(1, 2)]] Sampler2D meSceneDepthTexture;

struct MEFullscreenVaryings
{
    float4 position : SV_Position;
    float2 uv;  // 0..1, (0,0) = top left (texture space)
};

// One triangle that covers the screen: (0,0)-(2,0)-(0,2) in uv.
[shader("vertex")]
MEFullscreenVaryings vsFullscreen(uint vertexId : SV_VulkanVertexID)
{
    MEFullscreenVaryings o;
    o.uv = float2((vertexId << 1) & 2, vertexId & 2);
    o.position = float4(o.uv * 2.0 - 1.0, 0.0, 1.0);
    return o;
}

// The source image at uv (linear color).
float4 meSampleBlitSource(float2 uv) { return meBlitSourceTexture.SampleLevel(uv, 0); }
// The source as stored (no color conversion): exact copies.
float4 meSampleBlitSourceRaw(float2 uv) { return meBlitSourceTexture.SampleLevel(uv, 0); }

// Raw depth (1 = near, 0 = far) at uv.
float meSampleSceneDepth(float2 uv) { return meSceneDepthTexture.SampleLevel(uv, 0).r; }

// What a full-screen shader returns (linear).
float4 meOutput(float3 linearColor, float alpha) { return float4(max(linearColor, 0.0), alpha); }
