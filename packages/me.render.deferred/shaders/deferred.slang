// The lighting pass of the deferred lighting path (package me.render.deferred, src/DeferredLighting.cpp): one
// full-screen triangle over the camera color. Every pixel where a lit opaque material wrote the G-buffer
// (shaders/lib/me_gbuffer.slang of the Universal Render Pipeline) is lit with meShadeLit(), the function the
// forward path's psMain lights the same surface with, from the same frame set: the light clusters (point, spot,
// area and particle lights), the main light's cascades and the shadow atlas, sky, clouds, ambient occlusion, SSR,
// contact shadows and screen-space GI. Pixels without a surface are discarded (they keep the clear color; the
// sky and the forward materials are drawn after this pass).
//
// With MSAA the G-buffer has several samples per pixel. A pixel is lit once for every surface its samples see: the
// pass draws one triangle per sample (instance k), and instance k lights the surface that sample k sees and writes the
// result to every sample that sees it, unless an earlier sample saw it already (then it does nothing). The lit point is
// in the middle of those samples: the pixel's center when all of them see it. So the inside of a surface costs one
// lighting per pixel, as without MSAA, and only the edges between surfaces cost more.
//
// Leaves add light that comes through them: deferredleaves.slang is this file compiled for their material type. Both draw in the
// same pass, each only where the G-buffer has a surface of its own (meGBufferCovered).
//
//   set 0      the camera's frame set (me_core.slang)
//   set 1, 0   G-buffer target 0 (base color, occlusion)
//   set 1, 1   G-buffer target 1 (normal, smoothness)
//   set 1, 2   G-buffer target 2 (emission, coverage + metallic + highlight)
//   set 1, 3   the camera depth (the position is rebuilt from it)
//   set 1, 4   the light records of the objects (the pass Surface Lights, me_baselight.slang)
// psDeferredLightingMsaa reads the same five with several samples.
#define ME_MATERIAL_TEXTURES 5  // (me_tier.slang)
#define ME_RELIEF 1             // surfaces with a relief may be in its shadow (me_gbuffer.slang)
#include "me_core.slang"
#include "me_lighting.slang"
#include "me_gbuffer.slang"
#include "me_tier.slang"

[[vk::binding(0, 1)]] Sampler2D meGBuffer0;
[[vk::binding(1, 1)]] Sampler2D meGBuffer1;
[[vk::binding(2, 1)]] Sampler2D meGBuffer2;
[[vk::binding(3, 1)]] Sampler2D meGBufferDepth;
[[vk::binding(4, 1)]] [[vk::image_format("unknown")]] Texture2D<uint4> meSurfaceLights;

[[vk::binding(0, 1)]] ME_MS_TEXTURE(float4) meGBufferMs0;
[[vk::binding(1, 1)]] ME_MS_TEXTURE(float4) meGBufferMs1;
[[vk::binding(2, 1)]] ME_MS_TEXTURE(float4) meGBufferMs2;
[[vk::binding(3, 1)]] ME_MS_TEXTURE(float) meGBufferMsDepth;
[[vk::binding(4, 1)]] [[vk::image_format("unknown")]] ME_MS_TEXTURE(uint4) meSurfaceLightsMs;

struct DeferredVaryings
{
    float4 position : SV_Position;
    float2 uv;  // 0..1, (0,0) = top left
};

// One triangle that covers the screen.
[shader("vertex")]
DeferredVaryings vsDeferred(uint vertexId : SV_VulkanVertexID)
{
    DeferredVaryings o;
    o.uv = float2((vertexId << 1) & 2, vertexId & 2);
    o.position = float4(o.uv * 2.0 - 1.0, 0.0, 1.0);
    return o;
}

// A surface of the G-buffer, lit.
float3 deferredLight(float4 target0, float4 target1, float4 target2, uint4 light, float3 positionWS)
{
    MESurface surface;
    float highlight;
    meDecodeGBuffer(target0, target1, target2, surface, highlight);
    surface.light = meDecodeBaseLight(light);
    float3 color = meShadeLit(surface, positionWS, meViewDirection(positionWS));
    return lerp(color, float3(1.0, 0.65, 0.05), highlight * 0.45);  // editor selection, as psMain does it
}

[shader("fragment")]
float4 psDeferredLighting(DeferredVaryings v) : SV_Target
{
    int3 texel = int3(int2(v.position.xy), 0);
    float4 target2 = ME_LOAD(meGBuffer2, texel);
    if (!meGBufferCovered(target2.a))
        discard;  // no lit opaque surface of this path here, or one of the other pass
    float4 target0 = ME_LOAD(meGBuffer0, texel);
    float4 target1 = ME_LOAD(meGBuffer1, texel);
    float depth = ME_LOAD(meGBufferDepth, texel).r;
    uint4 light = uint4(0, 0, 0, 0);
    if (meSurfaceLightsDrawn())
        light = meSurfaceLights.Load(texel);
    return float4(deferredLight(target0, target1, target2, light, meWorldPositionFromDepth(v.uv, depth)), 1.0);
}

// ------------------------------------------------------------------------------ MSAA
struct DeferredMsaaVaryings
{
    float4 position : SV_Position;
    nointerpolation uint sampleIndex;
};

// The same triangle once per sample.
[shader("vertex")]
DeferredMsaaVaryings vsDeferredMsaa(uint vertexId : SV_VulkanVertexID, uint instanceId : SV_VulkanInstanceID)
{
    DeferredMsaaVaryings o;
    o.position = float4(float2((vertexId << 1) & 2, vertexId & 2) * 2.0 - 1.0, 0.0, 1.0);
    o.sampleIndex = instanceId;
    return o;
}

// Where the samples are in a pixel (the standard locations of Vulkan, Direct3D and WebGPU): 2, 4 and 8 of them.
static const float2 ME_SAMPLE_POSITIONS[14] = {
    float2(0.75, 0.75), float2(0.25, 0.25),
    float2(0.375, 0.125), float2(0.875, 0.375), float2(0.125, 0.625), float2(0.625, 0.875),
    float2(0.5625, 0.3125), float2(0.4375, 0.6875), float2(0.8125, 0.5625), float2(0.3125, 0.1875),
    float2(0.1875, 0.8125), float2(0.0625, 0.4375), float2(0.6875, 0.9375), float2(0.9375, 0.0625)
};

float3 deferredSamplePosition(int2 pixel, uint s, uint samples)
{
    float2 at = float2(pixel) + ME_SAMPLE_POSITIONS[samples - 2 + s];
    return meWorldPositionFromDepth(at * meFrame.screen.zw, meGBufferMsDepth.Load(pixel, int(s)));
}

// What decides whether another sample sees the same surface as this one.
struct DeferredSample
{
    float4 target0, target1, target2;
    uint4 light;
    float3 position;
    float reach;  // how far apart two samples of one surface can be in this pixel (m)
};

DeferredSample deferredSample(int2 pixel, uint s, uint samples)
{
    DeferredSample o;
    o.target0 = meGBufferMs0.Load(pixel, int(s));
    o.target1 = meGBufferMs1.Load(pixel, int(s));
    o.target2 = meGBufferMs2.Load(pixel, int(s));
    o.light = uint4(0, 0, 0, 0);
    if (meSurfaceLightsDrawn())
        o.light = meSurfaceLightsMs.Load(pixel, int(s));
    o.position = deferredSamplePosition(pixel, s, samples);
    // the pixel's size there, and along the view as much as the surface is tilted
    float2 at = float2(pixel) + ME_SAMPLE_POSITIONS[samples - 2 + s] + float2(1.0, 0.0);
    float size = length(meWorldPositionFromDepth(at * meFrame.screen.zw, meGBufferMsDepth.Load(pixel, int(s))) - o.position);
    float tilt = abs(dot(normalize(o.target1.xyz * 2.0 - 1.0), meViewDirection(o.position)));
    o.reach = size * (1.5 + 1.5 / max(tilt, 0.05));
    return o;
}

// (Triangles of one smooth surface meet inside pixels with slightly different values: lit once too.)
// position: the sample's, where it is one.
bool deferredSameSurface(DeferredSample a, int2 pixel, uint s, uint samples, out float3 position)
{
    position = a.position;
    float4 target2 = meGBufferMs2.Load(pixel, int(s));
    float3 emission = abs(target2.rgb - a.target2.rgb);
    if (abs(target2.a - a.target2.a) > 0.02 || any(emission > 0.02 * abs(a.target2.rgb) + 0.001))
        return false;
    float4 target1 = meGBufferMs1.Load(pixel, int(s));
    float3 bend = target1.xyz - a.target1.xyz;  // (half the distance between the normals: 0.015 is under 2 degrees)
    if (dot(bend, bend) > 0.015 * 0.015 || abs(target1.a - a.target1.a) > 0.02)
        return false;
    if (any(abs(meGBufferMs0.Load(pixel, int(s)) - a.target0) > 2.5 / 255.0))
        return false;
    position = deferredSamplePosition(pixel, s, samples);
    return length(position - a.position) <= a.reach;
}

struct DeferredMsaaOutput
{
    float4 color : SV_Target;
    uint coverage : SV_Coverage;
};

[shader("fragment")]
DeferredMsaaOutput psDeferredLightingMsaa(DeferredMsaaVaryings v)
{
    const int2 pixel = int2(v.position.xy);
    const uint own = v.sampleIndex;
    if (!meGBufferCovered(meGBufferMs2.Load(pixel, int(own)).a))
        discard;
    uint w, h, samples;
    meGBufferMsDepth.GetDimensions(w, h, samples);
    // The surfaces in the order of their first samples; `taken`: the samples whose surface is known. This instance lights
    // the surface that starts at its sample, if one does. (Inside a surface the first round ends all but instance 0.)
    uint taken = 0u, mask = 0u;
    DeferredSample first;
    float3 middle = float3(0, 0, 0);
    for (uint i = 0u; i <= own; ++i)
    {
        if ((taken & (1u << i)) != 0u || !meGBufferCovered(meGBufferMs2.Load(pixel, int(i)).a))
            continue;
        first = deferredSample(pixel, i, samples);
        mask = 1u << i;
        float3 sum = first.position;
        float count = 1.0;
        for (uint j = i + 1u; j < samples; ++j)
        {
            float3 position;
            if ((taken & (1u << j)) != 0u || !deferredSameSurface(first, pixel, j, samples, position))
                continue;
            mask |= 1u << j;
            sum += position;
            count += 1.0;
        }
        middle = sum / count;
        taken |= mask;
        if (i < own && (taken & (1u << own)) != 0u)
            discard;
    }
    DeferredMsaaOutput o;
    o.color = float4(deferredLight(first.target0, first.target1, first.target2, first.light, middle), 1.0);
    o.coverage = mask;
    return o;
}
