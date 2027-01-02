// Multi Engine shader library: reflection probes (docs/design/reflection-probes.md). Boxes in the world, each with a
// prefiltered cube of what is around one place in it. They are found through the light clusters: records of the light list
// of their own type, first in every cluster, in the order they cover each other. Included by me_lighting.slang; surfaces
// get them from meBaseReflection (me_baselight.slang).
#pragma once
#include "me_core.slang"

// Nits x 0.001, premultiplied by alpha (1: something is there, 0: the sky), along the axes of each probe's box.
[[vk::binding(29, 0)]] TextureCubeArray<float4> meReflectionProbeCubes;

#if ME_REFLECTION_PROBES
bool meHasReflectionProbes() { return meUsesReflectionProbes && meFrame.reflectionProbes.x > 0.5; }
#else
bool meHasReflectionProbes() { return false; }  // (too many textures for a browser: me_tier.slang)
#endif

float meLuminance(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }

// The mip that holds a perceptual roughness (reflectionProbeRoughness in C++ is the inverse). The last one is 4 pixels wide.
float meReflectionProbeMip(float perceptualRoughness)
{
    float last = meFrame.reflectionProbes.z;
    return clamp(last + 1.2 * log2(max(perceptualRoughness, 1e-3)), 0.0, last);
}

// Luminance of one probe towards a direction of its box; the sky where it saw it (skyDir: in the world).
float3 meReflectionProbeSample(float3 local, float slice, float roughness, float3 skyDir)
{
#if ME_REFLECTION_PROBES
    float4 s = meReflectionProbeCubes.SampleLevel(meSkySampler, float4(local, slice), meReflectionProbeMip(roughness));
#else
    float4 s = 0;
#endif
    float3 c = s.rgb * meFrame.reflectionProbes.y;
    if (s.a < 0.999)
        c += meReflection(skyDir, roughness) * (1.0 - s.a);
    return c;
}

// What the probes around a surface reflect along r. rgb: premultiplied, a: how much they cover (the rest is for the sky).
// light: the luminance of the light that reaches this place from around r (irradiance / pi), or below 0 when it is not known:
// a probe saw one place of the room; seen from a darker or brighter one, its reflections are as much darker or brighter, up
// to `most` times (1: only darker).
float4 meReflectionProbes(float3 positionWS, float3 normalWS, float3 r, float perceptualRoughness, float light, float most)
{
    if (!meHasReflectionProbes())
        return 0;
    uint2 cluster = meClusters[meClusterIndex(positionWS)];
    float3 sum = 0;
    float left = 1.0;
    for (uint i = 0; i < cluster.y && left > 0.004; ++i)
    {
        MELight probe = meLights[meLightIndices[cluster.x + i]];
        if (uint(probe.colorType.w) != ME_LIGHT_PROBE)
            break;  // (decals and lights follow the probes)
        float3x3 axes = float3x3(probe.right.xyz, probe.up.xyz, cross(probe.right.xyz, probe.up.xyz));  // world -> box
        float3 p = mul(axes, positionWS - probe.positionRange.xyz);
        float3 halfSize = probe.params.xyz;
        float3 away = max(abs(p) - halfSize, 0.0);
        float outside = length(away);
        // whole in the box, gone at the blend distance (a centimeter at least: walls lie on the box's sides)
        float weight = saturate(1.0 - (outside - 0.01) / max(probe.directionCos.w, 0.001));
        if (weight <= 0.0)
            continue;
        weight = weight * weight * (3.0 - 2.0 * weight) * probe.right.w;
        // outside: not on surfaces that look away from the box (the other side of the room's wall)
        if (outside > 0.0)
            weight *= saturate(2.0 - 2.0 * dot(mul(axes, normalWS), away / outside * sign(p)));
        if (weight <= 0.0)
            continue;
        float3 dir = mul(axes, r);
        float roughness = perceptualRoughness;
        if (probe.params.w > 0.5)
        {
            // where the reflected ray meets the box, seen from the place the picture was taken
            float3 from = clamp(p, -halfSize, halfSize);
            float3 d = select(abs(dir) < 1e-5, 1e-5, dir);
            float3 sides = (select(d > 0.0, halfSize, -halfSize) - from) / d;
            float reach = max(min(sides.x, min(sides.y, sides.z)), 0.0);
            float3 hit = from + dir * reach - probe.directionCos.xyz;
            float seen = max(length(hit), 1e-3);
            // the closer the wall, the sharper its reflection (Lagarde and de Rousiers, "Moving Frostbite to PBR")
            float sharper = clamp(reach / seen * perceptualRoughness, 0.0, perceptualRoughness);
            roughness = lerp(sharper, perceptualRoughness, perceptualRoughness);
            dir = hit / seen;
        }
        float slice = probe.colorType.x;
        float3 c = meReflectionProbeSample(dir, slice, roughness, r);
        if (light >= 0.0 && probe.colorType.z > 0.0)
        {
            float there = meLuminance(meReflectionProbeSample(mul(axes, r), slice, 1.0, r));
            c *= lerp(1.0, min(light / max(there, 1e-6), most), probe.colorType.z);
        }
        weight *= left;
        sum += c * (probe.colorType.y * weight);
        left -= weight;
    }
    return float4(sum, 1.0 - left);
}
