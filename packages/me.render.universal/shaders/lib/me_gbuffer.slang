// Multi Engine shader library: the G-buffer, what a deferred lighting path reads instead of lighting every
// material while it is drawn (package me.render.deferred, docs/design/deferred-rendering.md).
//
// Every lit opaque shader graph (and the default material) has a fragment entry point "psGBuffer" next to
// psMain (me_graph_main.slang): the same surface psMain lights (base color, normal after normal mapping,
// metallic, smoothness, emission, occlusion), written into three color targets instead:
//
//   target 0  RGBA8 unorm   rgb = base color, sRGB-encoded (0..1)   a = occlusion
//   target 1  RGBA16 float  rgb = normal (0..1)                     a = 1 + smoothness; 0 (the clear value) = no normal
//   target 2  RGBA16 float  rgb = emission (linear, not exposed)    a = 1 + metallic + 2 x editor selection highlight
//                                                                       (0..15); 0 (the clear value) = no surface here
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

MEGBufferOutput meEncodeGBuffer(MESurface s, float highlight)
{
    MEGBufferOutput o;
    o.target0 = float4(meLinearToSRGB(saturate(s.baseColor)), saturate(s.occlusion));
    o.target1 = float4(normalize(s.normalWS) * 0.5 + 0.5, 1.0 + saturate(s.smoothness));
    o.target2 = float4(clamp(s.emission, -ME_GBUFFER_MAX_EMISSION, ME_GBUFFER_MAX_EMISSION),
                       1.0 + saturate(s.metallic) + 2.0 * round(saturate(highlight) * ME_GBUFFER_HIGHLIGHTS));
    return o;
}

// False where no surface was written (the pixel keeps what is behind: the clear color, the sky).
bool meDecodeGBuffer(float4 target0, float4 target1, float4 target2, out MESurface s, out float highlight)
{
    s.baseColor = meSRGBToLinear(target0.rgb);
    s.occlusion = target0.a;
    s.normalWS = normalize(target1.xyz * 2.0 - 1.0);
    s.smoothness = saturate(target1.w - 1.0);
    float step = clamp(floor((target2.a - 1.0) * 0.5), 0.0, ME_GBUFFER_HIGHLIGHTS);
    s.metallic = saturate(target2.a - 1.0 - 2.0 * step);
    s.emission = target2.rgb;
    s.alpha = 1.0;
    s.light = meNoBaseLight();  // (not in these targets: the pass Surface Lights has it, me_baselight.slang)
    highlight = step / ME_GBUFFER_HIGHLIGHTS;
    return target2.a >= 0.5;
}
