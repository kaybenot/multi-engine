// Multi Engine shader library: the G-buffer, what a deferred lighting path reads instead of lighting every
// material while it is drawn (package me.render.deferred, docs/design/deferred-rendering.md).
//
// Every lit opaque shader graph (and the default material) has a fragment entry point "psGBuffer" next to
// psMain (me_graph_main.slang): the same surface psMain lights (base color, normal after normal mapping,
// metallic, smoothness, emission, occlusion), written into three color targets instead:
//
//   target 0  RGBA8 unorm   rgb = base color, sRGB-encoded (0..1)   a = occlusion
//   target 1  RGBA16 float  rgb = normal (0..1)                     a = 1 + smoothness (at least 1/1024: the prepass writes
//                                                                       1); 0 (the clear value) = no normal
//   target 2  RGBA16 float  rgb = emission (linear, not exposed)    a = 1 + metallic + 2 x editor selection highlight
//                                                                       (0..15); 0 (the clear value) = no surface here
//
// Leaves (material type, me_surface_types.slang) are marked by a minus: target 2's alpha is that value below 0. Its rgb is then
// the light they let through (translucency x its color) in place of the emission. Leaves that glow as well have both in
// there, less exactly, marked by a minus of their own (meGBufferPackGlow). The lighting pass draws once for each kind: a
// surface is lit by the shader of its type, and standard ones pay nothing for the others.
//
// Target 1 is also what the depth prepass writes (prepass.slang: alpha 1), so the screen-space effects read the
// G-buffer's normals in place of the prepass's, and the prepass can add the forward materials' normals to it.
//
// The depth is the camera's own depth buffer: the position is rebuilt from it. The lighting pass decodes the
// surface with meDecodeGBuffer() and lights it with meShadeLit(), the function psMain uses, so a surface looks
// the same whichever path lights it. The C++ mirror of this packing (tests, tools) is
// packages/me.render.deferred/include/me/render/deferred/GBuffer.h: change both together.
#pragma once
#include "me_core.slang"
#include "me_lighting.slang"  // MESurface

struct MEGBufferOutput
{
    float4 target0 : SV_Target0;
    float4 target1 : SV_Target1;
    float4 target2 : SV_Target2;
};

// The largest emission a half float keeps (larger values would become infinity).
static const float ME_GBUFFER_MAX_EMISSION = 65000.0;
// The steps of the editor's selection highlight.
static const float ME_GBUFFER_HIGHLIGHTS = 15.0;

// 15 bits in a half float below 0 (exponents 1 to 30, so none of them is infinite, denormal or 0).
float meGBufferBits(uint bits) { return -float(1024u + (bits & 1023u)) * exp2(float(bits >> 10u) - 24.0); }
uint meGBufferBitsOf(float packed)
{
    float exponent = clamp(floor(log2(-packed) + 1e-4), -14.0, 15.0);
    return (uint(exponent + 14.0) << 10u) | (uint(round(-packed * exp2(10.0 - exponent))) & 1023u);
}

// A glowing leaf's emission (11 bits: 0, then steps of 1.1 % from 2^-16 on) and what it lets through (0..1 in 15 steps, squared).
float3 meGBufferPackGlow(float3 emission, float3 through)
{
    uint3 e = uint3(round(clamp((log2(max(emission, 1e-8)) + 16.0) * (2046.0 / 32.0) + 1.0, 0.0, 2047.0)));
    uint3 t = uint3(round(sqrt(saturate(through)) * 14.0));
    uint3 bits = e | (t << 11u);  // (at most 14 x 2048 + 2047: 30 exponents)
    return float3(meGBufferBits(bits.x), meGBufferBits(bits.y), meGBufferBits(bits.z));
}

void meGBufferUnpackGlow(float3 packed, out float3 emission, out float3 through)
{
    uint3 bits = uint3(meGBufferBitsOf(packed.x), meGBufferBitsOf(packed.y), meGBufferBitsOf(packed.z));
    float3 e = float3(bits & 2047u), t = float3(bits >> 11u) / 14.0;
    emission = select(e < 0.5, float3(0, 0, 0), exp2((e - 1.0) * (32.0 / 2046.0) - 16.0));
    through = t * t;
}

// Whether a lighting pass compiled for this material type lights the surface with this alpha in target 2 (0: none is there).
bool meGBufferCovered(float mark)
{
#if ME_SURFACE_TYPE == ME_SURFACE_LEAVES
    return mark <= -0.5;
#else
    return mark >= 0.5;
#endif
}

MEGBufferOutput meEncodeGBuffer(MESurface s, float highlight)
{
    MEGBufferOutput o;
    o.target0 = float4(meLinearToSRGB(saturate(s.baseColor)), saturate(s.occlusion));
    o.target1 = float4(normalize(s.normalWS) * 0.5 + 0.5, 1.0 + clamp(s.smoothness, 1.0 / 1024.0, 1.0));
    o.target2 = float4(clamp(s.emission, -ME_GBUFFER_MAX_EMISSION, ME_GBUFFER_MAX_EMISSION),
                       1.0 + saturate(s.metallic) + 2.0 * round(saturate(highlight) * ME_GBUFFER_HIGHLIGHTS));
#if ME_SURFACE_TYPE == ME_SURFACE_LEAVES
    float3 through = max(s.type.translucencyColor, 0.0) * saturate(s.type.translucency);
    o.target2 = float4(any(s.emission > 0.0) ? meGBufferPackGlow(s.emission, through) : min(through, ME_GBUFFER_MAX_EMISSION), -o.target2.a);
#endif
    return o;
}

// False where no surface of this shader's material type (ME_SURFACE_TYPE: standard or leaves) was written.
bool meDecodeGBuffer(float4 target0, float4 target1, float4 target2, out MESurface s, out float highlight)
{
    s.baseColor = meSRGBToLinear(target0.rgb);
    s.occlusion = target0.a;
    s.normalWS = normalize(target1.xyz * 2.0 - 1.0);
    s.smoothness = saturate(target1.w - 1.0);
    const float mark = abs(target2.a);
    float step = clamp(floor((mark - 1.0) * 0.5), 0.0, ME_GBUFFER_HIGHLIGHTS);
    s.metallic = saturate(mark - 1.0 - 2.0 * step);
    s.emission = target2.rgb;
#if ME_SURFACE_TYPE
    s.type = mePlainSurfaceType(s.normalWS);  // (the normal without the normal map is not kept)
#endif
#if ME_SURFACE_TYPE == ME_SURFACE_LEAVES
    s.type.translucency = 1.0;
    s.type.translucencyColor = target2.rgb;
    s.emission = 0;
    if (target2.r < 0.0)
        meGBufferUnpackGlow(target2.rgb, s.emission, s.type.translucencyColor);
#endif
    s.alpha = 1.0;
    s.light = meNoBaseLight();  // (not in these targets: the pass Surface Lights has it, me_baselight.slang)
    highlight = step / ME_GBUFFER_HIGHLIGHTS;
    return meGBufferCovered(target2.a);
}
