// MSAA resolves (src/ScreenEffects.cpp), on PostProcess's descriptor layout. The opaque objects
// are drawn into multisampled color + depth; everything after them (sky, clouds, water, fog,
// transparents, post-processing) works on one sample per pixel:
//   psResolvePrepass  the prepass's depth + normals -> one sample per pixel for GTAO / SSR
//                     (sample 0 of both: the depth and the normal of the same surface)
//   psResolveLights   the light records of the same sample (me_baselight.slang)
//   psFarDepth        the farthest sample's depth: where any sample sees the sky, the sky and
//                     the clouds are drawn into the background image
//   psResolve         color: every sample weighted by 1 / (1 + luminance) (a tonemapped average:
//                     a bright highlight doesn't eat the edge), samples that saw nothing take the
//                     background; depth: the nearest sample (what fog, water and transparents
//                     are tested against)
#include "me_tier.slang"
#include "me_depth.slang"

[[vk::binding(1, 0)]] ME_MS_TEXTURE(float4) msColor;   // tex0
[[vk::binding(2, 0)]] ME_MS_TEXTURE(float) msDepth;    // tex1
[[vk::binding(3, 0)]] Sampler2D background;          // tex2 (psResolve)

uint msaaSampleCount()
{
    uint w, h, n;
    msDepth.GetDimensions(w, h, n);
    return n;
}

struct DepthNormal
{
    float4 normal : SV_Target0;
    float depth : SV_Depth;
};

// msColor holds the prepass normals here
[shader("fragment")]
DepthNormal psResolvePrepass(float4 position : SV_Position)
{
    const int2 p = int2(position.xy);
    DepthNormal o;
    o.normal = msColor.Load(p, 0);
    o.depth = msDepth.Load(p, 0);
    return o;
}

[shader("fragment")]
float psFarDepth(float4 position : SV_Position) : SV_Depth
{
    const int2 p = int2(position.xy);
    const uint n = msaaSampleCount();
    float d = ME_DEPTH_NEAR;
    for (uint s = 0; s < n; ++s) d = meDepthFarther(d, msDepth.Load(p, int(s)));
    return d;
}

// The pass Surface Lights (surfacelight.slang): sample 0, the surface psResolvePrepass keeps
[[vk::binding(1, 0)]] [[vk::image_format("unknown")]] ME_MS_TEXTURE(uint4) msLights;
[shader("fragment")]
uint4 psResolveLights(float4 position : SV_Position) : SV_Target { return msLights.Load(int2(position.xy), 0); }

struct ColorDepth
{
    float4 color : SV_Target0;
    float depth : SV_Depth;
};

[shader("fragment")]
ColorDepth psResolve(float4 position : SV_Position)
{
    const int2 p = int2(position.xy);
    const uint n = msaaSampleCount();
    const float4 sky = ME_LOAD(background, int3(p, 0));
    float4 sum = 0.0;
    float weights = 0.0;
    float nearest = ME_DEPTH_FAR;
    for (uint s = 0; s < n; ++s) {
        const float d = msDepth.Load(p, int(s));
        nearest = meDepthNearer(nearest, d);
        const float4 c = meDepthIsFar(d) ? sky : msColor.Load(p, int(s));
        const float w = 1.0 / (1.0 + max(dot(max(c.rgb, 0.0), float3(0.2126, 0.7152, 0.0722)), 0.0));
        sum += c * w;
        weights += w;
    }
    ColorDepth o;
    o.color = sum / max(weights, 1e-6);
    o.depth = nearest;
    return o;
}
