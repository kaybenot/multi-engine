// The lighting pass of the deferred lighting path (package me.render.deferred, src/DeferredLighting.cpp): one
// full-screen triangle over the camera color. Every pixel where a lit opaque material wrote the G-buffer
// (shaders/lib/me_gbuffer.slang of the Universal Render Pipeline) is lit with meShadeLit(), the function the
// forward path's psMain lights the same surface with, from the same frame set: the light clusters (point, spot,
// area and particle lights), the main light's cascades and the shadow atlas, sky, clouds, ambient occlusion, SSR,
// contact shadows and screen-space GI. Pixels without a surface are discarded (they keep the clear color; the
// sky and the forward materials are drawn after this pass).
//
//   set 0      the camera's frame set (me_core.slang)
//   set 1, 0   G-buffer target 0 (base color, occlusion)
//   set 1, 1   G-buffer target 1 (normal, smoothness, metallic)
//   set 1, 2   G-buffer target 2 (emission, coverage + highlight)
//   set 1, 3   the camera depth (the position is rebuilt from it)
#include "me_core.slang"
#include "me_lighting.slang"
#include "me_gbuffer.slang"

[[vk::binding(0, 1)]] Sampler2D meGBuffer0;
[[vk::binding(1, 1)]] Sampler2D meGBuffer1;
[[vk::binding(2, 1)]] Sampler2D meGBuffer2;
[[vk::binding(3, 1)]] Sampler2D meGBufferDepth;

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

[shader("fragment")]
float4 psDeferredLighting(DeferredVaryings v) : SV_Target
{
    int3 texel = int3(int2(v.position.xy), 0);
    float4 target2 = ME_LOAD(meGBuffer2, texel);
    if (target2.a < 0.5)
        discard;  // no lit opaque surface of this path here
    float4 target0 = ME_LOAD(meGBuffer0, texel);
    float4 target1 = ME_LOAD(meGBuffer1, texel);
    MESurface surface;
    float highlight;
    meDecodeGBuffer(target0, target1, target2, surface, highlight);

    float depth = ME_LOAD(meGBufferDepth, texel).r;
    float3 positionWS = meWorldPositionFromDepth(v.uv, depth);
    float3 color = meShadeLit(surface, positionWS, meViewDirection(positionWS));
    color = lerp(color, float3(1.0, 0.65, 0.05), highlight * 0.45);  // editor selection, as psMain does it
    return float4(color, 1.0);
}
