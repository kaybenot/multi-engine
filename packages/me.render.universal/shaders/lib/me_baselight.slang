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
};
static const uint ME_BASE_RECORD = 0x7FFFFFFFu;
static const uint ME_BASE_WAITS = 0x80000000u;  // marked for baking, but no bake holds its light yet (the editor's view shows it)

// Where a base light comes from (SurfaceLightSource in C++, me/render/SceneTypes.h).
static const uint ME_BASE_SKY = 0;        // the sky or the AmbientLight
static const uint ME_BASE_HARMONICS = 1;  // a record with harmonics of its own
static const uint ME_BASE_PROBES = 3;     // light probes around the place (me_probes.slang)

// A surface without a record.
MEBaseLight meNoBaseLight()
{
    MEBaseLight b;
    b.object = 0u;
    b.uv = float2(0, 0);
    return b;
}
MEBaseLight meObjectBaseLight(uint object, float2 uv)
{
    MEBaseLight b;
    b.object = object;
    b.uv = uv;
    return b;
}
// Of what a shader graph draws.
MEBaseLight meBaseLightOf(MEGraphInput g) { return meObjectBaseLight(g.instance.light, float2(0, 0)); }

// To the pass "Surface Lights" (RGBA16 uint, multisampled like the camera) and back; 0 = the clear value = no record.
uint4 meEncodeBaseLight(MEBaseLight b)
{
    uint2 uv = uint2(saturate(b.uv) * 65535.0 + 0.5);
    return uint4(uv, b.object & 0xFFFFu, b.object >> 16u);
}
MEBaseLight meDecodeBaseLight(uint4 texel)
{
    return meObjectBaseLight(texel.z | (texel.w << 16u), float2(texel.xy) / 65535.0);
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
};
MEBasePlace meBasePlace(MEBaseLight b, float3 positionWS, float3 normalWS)
{
    MEBasePlace place;
    place.light = b;
#if ME_OBJECT_LIGHT
    if (meHasLightRecord(b))
    {
        place.probes.l0 = place.probes.l1x = place.probes.l1y = place.probes.l1z = 0.0;
        place.probes.weight = 0.0;
        return place;
    }
#endif
    place.probes = meProbesAt(positionWS, normalWS);
    return place;
}

// For a surface with this normal: irradiance / pi, what diffuse color is multiplied by.
float3 meBaseIrradiance(MEBasePlace place, float3 normalWS)
{
#if ME_OBJECT_LIGHT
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
// the sky.
float3 meBaseReflection(MEBasePlace place, float3 positionWS, float3 normalWS, float3 r, float perceptualRoughness)
{
    if (!meHasReflectionProbes())
        return meBaseSkyReflection(place, r, perceptualRoughness);
    bool known = place.probes.weight > 0.5;
#if ME_OBJECT_LIGHT
    if (meHasLightRecord(place.light))
        known = uint(meObjectData[meLightRecordRow(place.light)].x) != ME_BASE_SKY;
#endif
    float4 probes = meReflectionProbes(positionWS, normalWS, r, perceptualRoughness, known ? meLuminance(meBaseIrradiance(place, r)) : -1.0, 8.0);
    return probes.a > 0.996 ? probes.rgb : probes.rgb + meBaseSkyReflection(place, r, perceptualRoughness) * (1.0 - probes.a);
}
float3 meBaseReflection(MEBaseLight b, float3 positionWS, float3 normalWS, float3 r, float perceptualRoughness)
{
    return meBaseReflection(meBasePlace(b, positionWS, normalWS), positionWS, normalWS, r, perceptualRoughness);
}
