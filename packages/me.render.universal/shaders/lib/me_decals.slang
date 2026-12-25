// Multi Engine shader library: decals (docs/design/decals.md). Boxes in the world that throw a picture onto the surfaces in
// them: they change the surface before it is lit, so it is lit once, in every lighting path. They are found through the light
// clusters like the reflection probes: records of the light list of their own type, between the probes and the lights in every
// cluster, in the order they are laid over each other. What a decal looks like (Material) is one more record of that list, which
// no cluster names, shared by all decals of a material: no buffer is added (WebGPU's fragment stage has none left).
// Fragment stages only: call meApplyDecals before anything that is not the same for all pixels of a triangle.
#pragma once
#include "me_lighting.slang"

// Two or three layers per material (src/Decals.cpp fills them from the material's maps, shaders/decal.slang):
//   color:    rgb = sRGB-encoded color x alpha, a = alpha
//   surface:  rg = normal (x, y in 0..1), b = roughness, a = metallic
//   emission: rgb = sRGB-encoded color
[[vk::binding(30, 0)]] Texture2DArray<float4> meDecalMaps;
#if !ME_BACKEND_WEBGPU
[[vk::binding(31, 0)]] SamplerState meDecalSampler;  // linear, clamped, mipmapped, anisotropic
#else
// (a browser gives a stage 16 samplers and materials want most of them: the sky's does, a little blurry at flat angles)
#define meDecalSampler meSkySampler
#endif

bool meHasDecals() { return meFrame.reflectionProbes.w > 0.5; }

// layers: the rendering layers of the object the surface belongs to (0: it gets no decals).
void meApplyDecals(inout MESurface s, float3 positionWS, float3 geometryNormalWS, uint layers)
{
#if ME_DECALS
    if (!meHasDecals())
        return;
    // The size of a pixel on the surface, once for all decals (their own derivatives would be wrong at the edges of the boxes).
    float3 dx = ddx(positionWS), dy = ddy(positionWS);
    if (layers == 0)
        return;
    uint2 cluster = meClusters[meClusterIndex(positionWS)];
    for (uint i = 0; i < cluster.y; ++i)
    {
        MELight d = meLights[meLightIndices[cluster.x + i]];
        uint type = uint(d.colorType.w);
        if (type == ME_LIGHT_PROBE)
            continue;
        if (type != ME_LIGHT_DECAL)
            break;  // (the lights follow)
        float3x3 axes = float3x3(d.right.xyz, d.up.xyz, cross(d.right.xyz, d.up.xyz));  // world -> box; the picture is seen from +z
        float3 halfSize = d.params.xyz;
        float3 p = mul(axes, positionWS - d.positionRange.xyz) / halfSize;
        if (any(abs(p) > 1.0))
            continue;
        uint opacityLayers = uint(d.colorType.y), layersAffects = uint(d.right.w);
        if ((((opacityLayers & 0xFFFFu) | ((layersAffects >> 3) << 16)) & layers) == 0)
            continue;
        float a = float(opacityLayers >> 16) / 255.0;
        a *= saturate((dot(axes[2], geometryNormalWS) - d.directionCos.w) * 5.0);  // too steep, or facing the other way
        a *= saturate((1.0 - abs(p.z)) / max(d.params.w, 1e-3));                    // near the ends of the box
        if (a <= 0.0)
            continue;

        MELight m = meLights[uint(d.colorType.x)];  // Material: see GpuDecalMaterial in src/Decals.h
        const float2 flip = float2(0.5, -0.5);
        float2 uv = p.xy * flip + 0.5;
        float2 uvDx = mul(axes, dx).xy / halfSize.xy * flip, uvDy = mul(axes, dy).xy / halfSize.xy * flip;
        float3 color = m.positionRange.rgb * d.directionCos.rgb;
        a *= m.positionRange.a;
        if (m.colorType.x >= 0.0)
        {
            float4 t = meDecalMaps.SampleGrad(meDecalSampler, float3(uv, m.colorType.x), uvDx, uvDy);
            color *= meSRGBToLinear(saturate(t.rgb / max(t.a, 1e-3)));
            a *= t.a;
        }
        if (a <= 0.002)
            continue;
        float4 surface = float4(0.5, 0.5, 1.0, 1.0);
        if (m.colorType.y >= 0.0)
            surface = meDecalMaps.SampleGrad(meDecalSampler, float3(uv, m.colorType.y), uvDx, uvDy);
        if ((layersAffects & 1u) != 0u)
        {
            s.baseColor = lerp(s.baseColor, color, a);
            s.emission *= 1.0 - a;
            s.alpha = lerp(s.alpha, 1.0, a);  // (on glass)
        }
        if ((layersAffects & 4u) != 0u)
        {
            s.metallic = lerp(s.metallic, saturate(surface.a * m.directionCos.x), a);
            s.smoothness = lerp(s.smoothness, saturate(1.0 - surface.b * (1.0 - m.directionCos.y)), a);
        }
        if ((layersAffects & 2u) != 0u && m.directionCos.z != 0.0)
        {
            // bends the normal there is, so the bumps of the surface below stay
            float2 n = (surface.rg * 255.0 - 128.0) / 127.0;
            float2 slope = n / max(sqrt(saturate(1.0 - dot(n, n))), 0.1) * (m.directionCos.z * a);
            float3 t = d.right.xyz - s.normalWS * dot(d.right.xyz, s.normalWS), b = d.up.xyz - s.normalWS * dot(d.up.xyz, s.normalWS);
            s.normalWS = normalize(s.normalWS + t * slope.x + b * slope.y);
        }
        float3 emission = m.params.rgb * d.colorType.z;
        if (any(emission > 0.0))
        {
            if (m.colorType.z >= 0.0)
                emission *= meSRGBToLinear(meDecalMaps.SampleGrad(meDecalSampler, float3(uv, m.colorType.z), uvDx, uvDy).rgb);
            s.emission += emission * a;
        }
    }
#endif
}
