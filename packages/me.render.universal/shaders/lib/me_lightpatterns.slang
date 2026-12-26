// Multi Engine shader library: patterns cast by lights (cookies) and light profiles (IES), docs/design/light-patterns.md.
// Every pattern in use is a layer of the array the maps of decals are in (src/Decals.cpp): a browser's shader reads 16 textures,
// and there is no room for another one. Included by me_lighting.slang.
#pragma once
#include "me_core.slang"

[[vk::binding(30, 0)]] Texture2DArray<float4> meDecalMaps;  // (a pattern: rgb = sRGB-encoded color)
#if !ME_BACKEND_WEBGPU
[[vk::binding(31, 0)]] SamplerState meDecalSampler;  // linear, clamped, mipmapped, anisotropic
#else
// (a browser gives a stage 16 samplers and materials want most of them: the sky's does, a little blurry at flat angles)
#define meDecalSampler meSkySampler
#endif

// How wide a pixel is at p (m): lights are shaded in loops, where the GPU cannot pick a mip by itself.
float mePixelSize(float3 p)
{
    float perMeter = meFrame.screen.y * 0.5 * abs(meFrame.proj[1].y);
    return (meFrame.cameraPos.w > 0.5 ? 1.0 : max(-meWorldToView(p).z, 0.0)) / max(perMeter, 1e-6);
}

float3 meLightPatternAt(float layer, float2 uv, float texel, float3 p)
{
#if ME_DECALS
    float mip = clamp(log2(max(mePixelSize(p) / max(texel, 1e-6), 1e-6)), 0.0, meFrame.lightPatterns.y);
    return meSRGBToLinear(meDecalMaps.SampleLevel(meDecalSampler, float3(uv, layer), mip).rgb);
#else
    return 1.0;  // (WebGPU, a material with many textures of its own: me_tier.slang)
#endif
}

// Parallel light: the pattern repeats every 1 / perMeter meters. d = from the light's position.
float3 meParallelPattern(float layer, float perMeter, float3 right, float3 up, float3 d, float3 p)
{
    return meLightPatternAt(layer, frac(float2(0.5, 0.5) + float2(dot(d, right), -dot(d, up)) * perMeter), 1.0 / max(perMeter * meFrame.lightPatterns.x, 1e-6), p);
}

// The picture in front of a lamp, over its cone. d = from the light, tangent = of the cone's half angle.
float3 meConePattern(float layer, float3 forward, float3 right, float3 up, float tangent, float3 d, float3 p)
{
    float reach = max(dot(d, forward), 1e-4) * tangent;
    float2 uv = float2(0.5, 0.5) + float2(dot(d, right), -dot(d, up)) * (0.5 / reach);
    return meLightPatternAt(layer, uv, 2.0 * reach / meFrame.lightPatterns.x, p);
}

// A panorama around the lamp: its lower edge is where `axis` points.
float3 meRoundPattern(float layer, float3 axis, float3 right, float3 front, float3 d, float3 p)
{
    float distance = max(length(d), 1e-4);
    d /= distance;
    float2 uv = float2(atan2(dot(d, right), dot(d, front)) / (2.0 * ME_PI) + 0.5, 1.0 - acos(clamp(dot(d, axis), -1.0, 1.0)) / ME_PI);
    return meLightPatternAt(layer, uv, ME_PI * distance / meFrame.lightPatterns.x, p);
}

// What the main light's pattern lets through at p.
float3 meMainLightPattern(float3 p)
{
    float layer = meFrame.sunPattern[0].w;
    if (!meUsesLightPatterns || layer < 0.5)
        return 1.0;
    return meParallelPattern(layer - 1.0, meFrame.sunPattern[1].w, meFrame.sunPattern[0].xyz, meFrame.sunPattern[1].xyz, p - meFrame.sunPattern[2].xyz, p);
}
