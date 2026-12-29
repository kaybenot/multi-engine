// Multi Engine shader library: the base light of a surface, what reaches it from its surroundings (not from the
// lights drawn this frame). This file is the one place that chooses where it comes from. Materials (meShadeLit),
// screen-space GI (ssgi.slang), water, fog and particles all ask here, so a new source is added here once and
// everything uses it (docs/design/base-light.md):
//
//   1. the object's own record (DrawItem::light in C++): a lightmap, a prefab's bake, light probes sampled for it
//   2. what is known about the place (light probes, me_probes.slang): by position, for every surface and for the air
//   3. the sky, or the AmbientLight's gradient
//
// Included by me_lighting.slang, after the functions of the sky it falls back to.
//
// ME_OBJECT_LIGHT = 0 before the include leaves out the records: shaders whose surfaces never have one (terrain,
// water, particles) save a storage buffer that way (WebGPU has 8 per stage).
#pragma once
#include "me_core.slang"
#include "me_probes.slang"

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
static const uint ME_BASE_PROBES = 3;     // light probes around the place (me_probes.slang)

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
bool meHasLightRecord(MEBaseLight b) { return meUsesLightRecords && (b.object & ME_BASE_RECORD) != 0u; }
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
#if ME_LIGHTMAP_DATA
        if (layers.y >= 0.0)
            data = meLightmapData.SampleLevel(meSkySampler, float3(uv, layers.y), 0);
#else
        if (o.occlusion)
            data.a = 1.0;  // (not known: as open as without a map)
#endif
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
    return meProbesAt(positionWS, 0.0).weight > 0.5 ? ME_BASE_PROBES : ME_BASE_SKY;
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

// What the place knows, found once for as many questions as there are (screen-space GI asks for many directions).
struct MEBasePlace
{
    MEBaseLight light;
    MEProbeSample probes;
#if ME_OBJECT_LIGHT
    MELightmap map;
    bool mapped;  // its light is in the lightmaps
#endif
};
// Without the probes' answer.
MEBasePlace meUnknownPlace(MEBaseLight b)
{
    MEBasePlace place;
    place.light = b;
#if ME_OBJECT_LIGHT
    place.mapped = false;
    place.map.light = place.map.bend = 0.0;
    place.map.open = 0.0;
    place.map.occlusion = false;
#endif
    place.probes.l0 = place.probes.l1x = place.probes.l1y = place.probes.l1z = 0.0;
    place.probes.weight = 0.0;
    return place;
}
// `side`: 1: the camera sees it, there is free air towards it; 0: a place that a ray met; -1: the other side of something thin that
// the camera sees (what shines through it), the free air is away from the camera.
MEBasePlace meBasePlace(MEBaseLight b, float3 positionWS, float3 normalWS, float side = 1.0)
{
    MEBasePlace place;
    place.light = b;
#if ME_OBJECT_LIGHT
    place.mapped = meHasLightRecord(b) && uint(meObjectData[meLightRecordRow(b)].x) == ME_BASE_LIGHTMAP;
    place.map.light = place.map.bend = 0.0;
    place.map.open = 0.0;
    place.map.occlusion = false;
    if (place.mapped)
        place.map = meLightmapSample(b);
    if (meHasLightRecord(b))
    {
        place.probes.l0 = place.probes.l1x = place.probes.l1y = place.probes.l1z = 0.0;
        place.probes.weight = 0.0;
        return place;
    }
#endif
    const float3 toViewer = meFrame.cameraPos.w > 0.5 ? -meFrame.cameraDir.xyz * 1e3 : (meFrame.cameraPos.xyz - positionWS) * 0.5;
    place.probes = meProbesAt(positionWS, normalWS, toViewer * side);
    return place;
}

// For a surface with this normal: irradiance / pi, what diffuse color is multiplied by.
float3 meBaseIrradiance(MEBasePlace place, float3 normalWS)
{
#if ME_OBJECT_LIGHT
    if (place.mapped)
    {
        if (place.map.occlusion)  // the sky's light from where the place is open to it
            return meAmbient(normalize(place.map.bend + normalWS)) * (place.map.open * meObjectData[meLightRecordRow(place.light)].z);
        return place.map.light * max(1.0 + dot(normalWS - place.light.normal, place.map.bend), 0.0);
    }
    if (meHasLightRecord(place.light))
        return meRecordHarmonics(meLightRecordRow(place.light), normalWS, 1.0);
#endif
    const float w = place.probes.weight;
    float3 light = w < 0.999 ? meAmbient(normalWS) * (1.0 - w) : 0.0;
    if (w > 0.0)
        light += meProbeIrradiance(place.probes, normalWS) * meFrame.exposure.x;
    return light;
}
float3 meBaseIrradiance(MEBaseLight b, float3 positionWS, float3 normalWS) { return meBaseIrradiance(meBasePlace(b, positionWS, normalWS), normalWS); }

// What arrives from one direction (radiance, smooth: for diffuse light). Screen-space GI takes it for the directions
// the screen says nothing about.
float3 meBaseRadiance(MEBasePlace place, float3 directionWS)
{
#if ME_OBJECT_LIGHT
    if (place.mapped)
        return meLightmapRadiance(place.light, place.map, directionWS);
    if (meHasLightRecord(place.light))
        return meRecordHarmonics(meLightRecordRow(place.light), directionWS, 1.5);
#endif
    const float w = place.probes.weight;
    float3 light = 0.0;
    if (w < 0.999)
        light = (meSkyLighting() ? meSkyRadiance(directionWS) * meFrame.sky.w : meAmbient(directionWS)) * (1.0 - w);
    if (w > 0.0)
        light += meProbeRadiance(place.probes, directionWS) * meFrame.exposure.x;
    return light;
}

// The average over every direction at a place in the air: fog, water, what scatters light evenly.
float3 meBaseAverage(float3 positionWS)
{
    const MEProbeSample s = meProbesAt(positionWS, 0.0);
    return meAmbientAverage() * (1.0 - s.weight) + s.l0 * meFrame.exposure.x;
}

// The sky reflected along r, for a perceptual roughness (0..1), as this place sees it. Where light probes know the place, the sky
// is only reflected as far as it is what lights the place from there: a room reflects the light of the room (soft, without a
// picture), a place outside the sky. In between both, together as bright as the probes say.
float3 meBaseSkyReflection(MEBasePlace place, float3 r, float perceptualRoughness)
{
    const float3 sky = meReflection(r, perceptualRoughness);
    const float w = place.probes.weight;
    if (w <= 0.0)
        return sky;
    const bool lit = meSkyLighting();
    const float3 near = meProbeRadiance(place.probes, r) * (meFrame.exposure.x / w);
    const float measured = meLuminance(near), above = meLuminance(lit ? meSkyRadiance(r) * meFrame.sky.w : meAmbient(r));
    const float agree = min(measured, above) / max(max(measured, above), 1e-6);  // 1: the light from there is as bright as the sky's
    const float strength = lit && meFrame.sky.w > 0.0 ? meFrame.sky.y / meFrame.sky.w : 1.0;  // the sky's reflections may be turned up or down
    const float bright = measured < above ? agree : 1.0 / max(agree, 1e-6);
    const float3 here = sky * min(agree * bright, 1.0) + near * ((1.0 - agree) * strength);
    return lerp(sky, here, w);
}

// The surroundings of a surface reflected along r, for a perceptual roughness (0..1): where screen-space reflections found
// nothing. Reflection probes (as bright as the base light of this place, where something better than the sky knows it), then
// what the base light knows of the place, then the sky.
float3 meBaseReflection(MEBasePlace place, float3 positionWS, float3 normalWS, float3 r, float perceptualRoughness)
{
    float3 rest = 0.0;
    float4 probes = 0.0;
    if (meHasReflectionProbes())
    {
        bool known = place.probes.weight > 0.5;
#if ME_OBJECT_LIGHT
        if (meHasLightRecord(place.light))
            known = uint(meObjectData[meLightRecordRow(place.light)].x) != ME_BASE_SKY;
#endif
        probes = meReflectionProbes(positionWS, normalWS, r, perceptualRoughness, known ? meLuminance(meBaseIrradiance(place, r)) : -1.0, 8.0);
        if (probes.a > 0.996)
            return probes.rgb;
    }
#if ME_OBJECT_LIGHT
    // a lightmap knows how open the place is: a closed room reflects its own light, not the sky
    if (place.mapped)
    {
        rest = meReflection(r, perceptualRoughness) * place.map.open;
        if (!place.map.occlusion)
            rest += meLightmapRadiance(place.light, place.map, r) * (1.0 - place.map.open);
    }
    else
#endif
        rest = meBaseSkyReflection(place, r, perceptualRoughness);
    return probes.rgb + rest * (1.0 - probes.a);
}
float3 meBaseReflection(MEBaseLight b, float3 positionWS, float3 normalWS, float3 r, float perceptualRoughness)
{
    return meBaseReflection(meBasePlace(b, positionWS, normalWS), positionWS, normalWS, r, perceptualRoughness);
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
#if ME_LIGHTMAP_DATA
                if (layers.z >= 0.0)
                    texel = meLightmapData.SampleLevel(meSkySampler, float3(b.uv * place.xy + place.zw, layers.z), 0);
#endif
                mask += texel * layers.w;
            }
            return mask;
        }
    }
#endif
    return float4(1, 1, 1, 1);
}
// One light's channel (1-4; 0: it has none, all of its light).
#if ME_OBJECT_LIGHT
float meMaskChannel(float4 mask, float channel) { return !meUsesLightRecords || channel < 0.5 ? 1.0 : mask[min(uint(channel + 0.5) - 1u, 3u)]; }
#else
float meMaskChannel(float4 mask, float channel) { return 1.0; }  // (never in a shadow mask)
#endif
