// Multi Engine shader library: the G-buffer, what a deferred lighting path reads instead of lighting every
// material while it is drawn (package me.render.deferred, docs/design/deferred-rendering.md).
//
// Every lit opaque shader graph (and the default material) has a fragment entry point "psGBuffer" next to
// psMain (me_graph_main.slang): the same surface psMain lights (base color, normal after normal mapping,
// metallic, smoothness, emission, occlusion), written into three color targets instead:
//
//   target 0  RGBA8 unorm   rgb = base color, sRGB-encoded (0..1)   a = occlusion
//   target 1  RGBA16 float  xy  = normal, octahedral (0..1)         z = smoothness, w = metallic
//   target 2  RGBA16 float  rgb = emission (linear, not exposed)    a = 1 + editor selection highlight (0..1);
//                                                                       0 (the clear value) = no surface here
//
// The depth is the camera's own depth buffer: the position is rebuilt from it. The lighting pass decodes the
// surface with meDecodeGBuffer() and lights it with meShadeLit(), the function psMain uses, so a surface looks
// the same whichever path lights it. The C++ mirror of this packing (tests, tools) is
// packages/me.render.deferred/include/me/render/deferred/GBuffer.h: change both together.
#pragma once
#include "me_core.slang"
#include "me_lighting.slang"  // MESurface
#include "me_screen.slang"    // meOctEncode, meOctDecode

struct MEGBufferOutput
{
    float4 target0 : SV_Target0;
    float4 target1 : SV_Target1;
    float4 target2 : SV_Target2;
};

// The largest emission a half float keeps (larger values would become infinity).
static const float ME_GBUFFER_MAX_EMISSION = 65000.0;

MEGBufferOutput meEncodeGBuffer(MESurface s, float highlight)
{
    MEGBufferOutput o;
    o.target0 = float4(meLinearToSRGB(saturate(s.baseColor)), saturate(s.occlusion));
    o.target1 = float4(meOctEncode(normalize(s.normalWS)), saturate(s.smoothness), saturate(s.metallic));
    o.target2 = float4(clamp(s.emission, -ME_GBUFFER_MAX_EMISSION, ME_GBUFFER_MAX_EMISSION), 1.0 + saturate(highlight));
    return o;
}

// False where no surface was written (the pixel keeps what is behind: the clear color, the sky).
bool meDecodeGBuffer(float4 target0, float4 target1, float4 target2, out MESurface s, out float highlight)
{
    s.baseColor = meSRGBToLinear(target0.rgb);
    s.occlusion = target0.a;
    s.normalWS = meOctDecode(target1.xy);
    s.smoothness = target1.z;
    s.metallic = target1.w;
    s.emission = target2.rgb;
    s.alpha = 1.0;
    highlight = saturate(target2.a - 1.0);
    return target2.a >= 0.5;
}
