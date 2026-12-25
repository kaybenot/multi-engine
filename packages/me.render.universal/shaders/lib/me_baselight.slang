// Multi Engine shader library: the base light of a surface, what reaches it from its surroundings (not from the
// lights drawn this frame). This file is the one place that chooses where it comes from. Materials (meShadeLit),
// screen-space GI (ssgi.slang), water, fog and particles all ask here, so a new source is added here once and
// everything uses it (docs/design/base-light.md):
//
//   1. the object's own record (DrawItem::light in C++): a lightmap, a prefab's bake, light probes sampled for it
//   2. what is known about the place (probes placed in the world): by position, for every surface and for the air
//   3. the sky, or the AmbientLight's gradient
//
// Included by me_lighting.slang, after the functions of the sky it falls back to.
//
// ME_OBJECT_LIGHT = 0 before the include leaves out the records: shaders whose surfaces never have one (terrain,
// water, particles) save a storage buffer that way (WebGPU has 8 per stage).
#pragma once
#include "me_core.slang"

#ifndef ME_OBJECT_LIGHT
#define ME_OBJECT_LIGHT 1
#endif

// The light an object brings along: which record, and where in it (its lightmap's uv). Part of MESurface, so it
// goes wherever the surface goes; the pass "Surface Lights" hands it to passes that only see the screen.
struct MEBaseLight
{
    uint object;    // SceneInstance::light: ME_BASE_RECORD bits = the record's first row in meObjectData + 1 (0: none)
    float2 uv;      // of its lightmap (0..1); 0 for records without one
    float3 normal;  // of the surface itself (world, without normal map): what a directional lightmap is relative to
};
static const uint ME_BASE_RECORD = 0x0007FFFFu;  // (19 bits: what the pass "Surface Lights" has room for)
static const uint ME_BASE_WAITS = 0x80000000u;  // marked for baking, but no bake holds its light yet (the editor's view shows it)

// Where a base light comes from (SurfaceLightSource in C++, me/render/SceneTypes.h).
static const uint ME_BASE_SKY = 0;        // the sky or the AmbientLight
static const uint ME_BASE_HARMONICS = 1;  // a record with harmonics of its own
static const uint ME_BASE_LIGHTMAP = 2;   // a place in the lightmaps (package me.lightmaps)

// Lightmaps (docs/design/lightmaps.md): two arrays every baked page is a layer of; placeholders without any.
//   meLightmapLight  rgb = what the surface shows of the light reaching it (irradiance / pi, nits x ME_LIGHTMAP_SCALE)
//   meLightmapData   direction layers: rgb = how the light changes with the normal (x 0.25 + 0.5), a = how open the place is
//                    to the sky; mask layers: how much of up to four lights reaches it (the shadows of what stands still)
[[vk::binding(36, 0)]] Texture2DArray<float4> meLightmapLight;
[[vk::binding(37, 0)]] Texture2DArray<float4> meLightmapData;
static const float ME_LIGHTMAP_SCALE = 0.25;

// A surface without a record.
MEBaseLight meNoBaseLight()
{
    MEBaseLight b;
    b.object = 0u;
    b.uv = float2(0, 0);
    b.normal = float3(0, 1, 0);
    return b;
}
MEBaseLight meObjectBaseLight(uint object, float2 uv, float3 normalWS)
{
    MEBaseLight b;
    b.object = object;
    b.uv = uv;
    b.normal = normalWS;
    return b;
}
// Of what a shader graph draws. (The normal the bake saw: the front's, also on the back of a two-sided surface.)
MEBaseLight meBaseLightOf(MEGraphInput g)
{
#if defined(ME_TWO_SIDED) && ME_TWO_SIDED
    return meObjectBaseLight(g.instance.light, g.lightUv, g.frontFace ? g.normalWS : -g.normalWS);
#else
    return meObjectBaseLight(g.instance.light, g.lightUv, g.normalWS);
#endif
}

// To the pass "Surface Lights" (RGBA16 uint, multisampled like the camera) and back; 0 = the clear value = no record.
// x, y: the uv in 15 bits each, "waits" and the record's bit 18 above them; z: the normal (octahedral, 7 + 7 bits) and
// bits 16 and 17; w: bits 0-15.
uint4 meEncodeBaseLight(MEBaseLight b)
{
    uint2 uv = uint2(saturate(b.uv) * 32767.0 + 0.5);
    uint2 n = uint2(meOctEncode(b.normal) * 126.0 + 0.5);  // (even: the axes are exact)
    uint record = b.object & ME_BASE_RECORD;
    return uint4(uv.x | ((b.object >> 31u) << 15u), uv.y | ((record >> 18u) << 15u), n.x | (n.y << 7u) | (((record >> 16u) & 3u) << 14u), record & 0xFFFFu);
}
MEBaseLight meDecodeBaseLight(uint4 texel)
{
    uint record = texel.w | ((texel.z >> 14u) << 16u) | ((texel.y >> 15u) << 18u);
    float2 n = float2(float(texel.z & 127u), float((texel.z >> 7u) & 127u)) / 126.0;
    return meObjectBaseLight(record | ((texel.x >> 15u) << 31u), float2(texel.xy & 32767u) / 32767.0, meOctDecode(n));
}
// True when the renderer drew that pass this frame (else its texture is a placeholder: nothing has a record).
bool meSurfaceLightsDrawn() { return meFrame.ao.z > 0.5; }

// ------------------------------------------------------------------------------ records
// Row 0: x = source (ME_BASE_*), y = 1 complete (below), z = strength; then the source's rows.
#if ME_OBJECT_LIGHT
bool meHasLightRecord(MEBaseLight b) { return (b.object & ME_BASE_RECORD) != 0u; }
uint meLightRecordRow(MEBaseLight b) { return (b.object & ME_BASE_RECORD) - 1u; }

// Harmonics L1 of the luminance reaching the object, rows 1-4: rgb of L0, L1 y, z, x (as meSkyHarmonics: irradiance / pi),
// in nits. band1: 1 for irradiance, 1.5 for radiance (undoes the cosine lobe). L1 is held to what keeps every
// direction >= 0.
float3 meRecordHarmonics(uint row, float3 dir, float band1)
{
    float3 l0 = meObjectData[row + 1u].rgb * 0.282095;
    float3 l1 = (meObjectData[row + 2u].rgb * dir.y + meObjectData[row + 3u].rgb * dir.z + meObjectData[row + 4u].rgb * dir.x) * (0.488603 * band1);
    return max(l0 + l1, 0.0) * (meObjectData[row].z * meFrame.exposure.x);
}

// A lightmap's record: row 0 w = how many layers are mixed (1-4: two sets, and a page's small version while the page itself
// comes); then two rows each: uv scale and offset of the object's place; light layer, direction layer, mask layer (-1: none),
// weight.
struct MELightmap
{
    float3 light;    // for the surface's own normal; pre-exposed
    float3 bend;     // how it changes with the normal: light x (1 + dot(normal - its own, bend))
    float open;      // how much of the sky it sees (0..1, cosine-weighted)
    bool occlusion;  // no light, only how open it is: `bend` is the direction it is open to, the light is the sky's
};
MELightmap meLightmapSample(MEBaseLight b)
{
    MELightmap o;
    o.light = 0;
    o.bend = 0;
    o.open = 0;
    o.occlusion = false;
    uint row = meLightRecordRow(b);
    uint count = min(uint(meObjectData[row].w), 4u);
    float brightness = 0.0;
    for (uint i = 0u; i < count; ++i)
    {
        float4 place = meObjectData[row + 1u + 2u * i];
        float4 layers = meObjectData[row + 2u + 2u * i];
        float2 uv = b.uv * place.xy + place.zw;
        float3 light = 0;
        float weight = layers.w;
        if (layers.x >= 0.0)
        {
            light = meLightmapLight.SampleLevel(meSkySampler, float3(uv, layers.x), 0).rgb;
            weight *= dot(light, float3(0.2126, 0.7152, 0.0722)) + 1e-6;  // (the direction of two sets mixed: the brighter one's counts more)
        }
        else
            o.occlusion = true;
        float4 data = float4(0.5, 0.5, 0.5, 0.0);
        if (layers.y >= 0.0)
            data = meLightmapData.SampleLevel(meSkySampler, float3(uv, layers.y), 0);
        o.light += light * layers.w;
        o.bend += (data.rgb * 4.0 - 2.0) * weight;
        o.open += data.a * layers.w;
        brightness += weight;
    }
    o.light *= meObjectData[row].z * meFrame.exposure.x / ME_LIGHTMAP_SCALE;
    o.bend /= max(brightness, 1e-12);
    if (o.occlusion)
        o.bend = dot(o.bend, o.bend) > 1e-6 ? normalize(o.bend) : b.normal;
    return o;
}

// What reaches the surface from the direction d (radiance). Light only from the open part of the sky for a map of
// occlusion alone.
float3 meLightmapRadiance(MEBaseLight b, MELightmap m, float3 d)
{
    if (m.occlusion)
    {
        float edge = sqrt(saturate(1.0 - m.open));  // the cone that lets this much through: sin^2 = open
        float inside = smoothstep(edge - 0.2, edge + 0.2, dot(d, m.bend));
        return (meSkyLighting() ? meSkyRadiance(d) * meFrame.sky.w : meAmbient(d)) * (inside * meObjectData[meLightRecordRow(b)].z);
    }
    return m.light * max(1.0 + 1.5 * dot(d, m.bend) - dot(b.normal, m.bend), 0.0);
}
#endif

// Where the base light of a surface comes from (ME_BASE_*).
uint meBaseSource(MEBaseLight b, float3 positionWS)
{
#if ME_OBJECT_LIGHT
    if (meHasLightRecord(b))
        return uint(meObjectData[meLightRecordRow(b)].x);
#endif
    return ME_BASE_SKY;
}

// True when the base light holds everything that does not move, bounces and the objects' occlusion included (a
// lightmap). Screen-space GI then adds only what moving objects change; otherwise it brings the near surroundings
// itself and the base light fills the directions it cannot see. So no light is counted twice.
bool meBaseComplete(MEBaseLight b)
{
#if ME_OBJECT_LIGHT
    if (meHasLightRecord(b))
        return meObjectData[meLightRecordRow(b)].y > 0.5;
#endif
    return false;
}

// ------------------------------------------------------------------------------ the light
// All of them are pre-exposed, like the lights.

// For a surface with this normal: irradiance / pi, what diffuse color is multiplied by.
float3 meBaseIrradiance(MEBaseLight b, float3 positionWS, float3 normalWS)
{
#if ME_OBJECT_LIGHT
    if (meBaseSource(b, positionWS) == ME_BASE_LIGHTMAP)
    {
        MELightmap m = meLightmapSample(b);
        if (m.occlusion)  // the sky's light from where the place is open to it
            return meAmbient(normalize(m.bend + normalWS)) * (m.open * meObjectData[meLightRecordRow(b)].z);
        return m.light * max(1.0 + dot(normalWS - b.normal, m.bend), 0.0);
    }
    if (meHasLightRecord(b))
        return meRecordHarmonics(meLightRecordRow(b), normalWS, 1.0);
#endif
    return meAmbient(normalWS);
}

// What arrives from one direction (radiance, smooth: for diffuse light). Screen-space GI takes it for the directions
// the screen says nothing about.
float3 meBaseRadiance(MEBaseLight b, float3 positionWS, float3 directionWS)
{
#if ME_OBJECT_LIGHT
    if (meBaseSource(b, positionWS) == ME_BASE_LIGHTMAP)
        return meLightmapRadiance(b, meLightmapSample(b), directionWS);
    if (meHasLightRecord(b))
        return meRecordHarmonics(meLightRecordRow(b), directionWS, 1.5);
#endif
    return meSkyLighting() ? meSkyRadiance(directionWS) * meFrame.sky.w : meAmbient(directionWS);
}

// The average over every direction at a place in the air: fog, water, what scatters light evenly.
float3 meBaseAverage(float3 positionWS) { return meAmbientAverage(); }

// The surroundings of a surface reflected along r, for a perceptual roughness (0..1): where screen-space reflections found
// nothing. Reflection probes (as bright as the base light of this place, where something better than the sky knows it), then
// what the base light knows of the place, then the sky.
float3 meBaseReflection(MEBaseLight b, float3 positionWS, float3 normalWS, float3 r, float perceptualRoughness)
{
    float4 probes = 0.0;
    uint source = meBaseSource(b, positionWS);
    if (meHasReflectionProbes())
    {
        float light = source == ME_BASE_SKY ? -1.0 : meLuminance(meBaseIrradiance(b, positionWS, r));
        probes = meReflectionProbes(positionWS, normalWS, r, perceptualRoughness, light, 8.0);
        if (probes.a > 0.996)
            return probes.rgb;
    }
    float3 rest = meReflection(r, perceptualRoughness);
#if ME_OBJECT_LIGHT
    // a lightmap knows how open the place is: a closed room reflects its own light, not the sky
    if (source == ME_BASE_LIGHTMAP)
    {
        MELightmap m = meLightmapSample(b);
        rest *= m.open;
        if (!m.occlusion)
            rest += meLightmapRadiance(b, m, r) * (1.0 - m.open);
    }
#endif
    return probes.rgb + rest * (1.0 - probes.a);
}

// How much of the lights with a place in the shadow mask reaches the surface past what stands still (one channel each,
// 1 = all of it): Mixed lights use it where no shadow map is drawn, the main light beyond its shadow distance.
float4 meBaseShadowMask(MEBaseLight b)
{
#if ME_OBJECT_LIGHT
    if (meHasLightRecord(b))
    {
        uint row = meLightRecordRow(b);
        if (uint(meObjectData[row].x) == ME_BASE_LIGHTMAP)
        {
            uint count = min(uint(meObjectData[row].w), 4u);
            float4 mask = 0;
            for (uint i = 0u; i < count; ++i)
            {
                float4 place = meObjectData[row + 1u + 2u * i];
                float4 layers = meObjectData[row + 2u + 2u * i];
                float4 texel = float4(1, 1, 1, 1);
                if (layers.z >= 0.0)
                    texel = meLightmapData.SampleLevel(meSkySampler, float3(b.uv * place.xy + place.zw, layers.z), 0);
                mask += texel * layers.w;
            }
            return mask;
        }
    }
#endif
    return float4(1, 1, 1, 1);
}
// One light's channel (1-4; 0: it has none, all of its light).
float meMaskChannel(float4 mask, float channel) { return channel < 0.5 ? 1.0 : mask[min(uint(channel + 0.5) - 1u, 3u)]; }
