// Multi Engine shader library: lighting (the "Lit" master of shader graphs and the default
// material). Metallic workflow, GGX specular; main light (sun) + hemisphere ambient + any number
// of point, spot and area lights, with shadows (me_shadows.slang).
//
// Render path: clustered forward. The view frustum is split into a grid of clusters (tiles on
// screen x exponential depth slices); every frame the renderer assigns lights to the clusters
// they touch (CPU, ClusteredForward.cpp), and a pixel only loops over the lights of its cluster.
// Renderer extensions may add lights they compute on the GPU (the particle lights of package me.vfx:
// VFX Graph's Output Particle Light): they bin them into the same grid every view, and they are read
// here too ("extension lights"), so they light everything.
#pragma once
#include "me_core.slang"
#include "me_shadows.slang"
#include "me_screen.slang"
#include "me_lightpatterns.slang"
#include "me_lightmemory.slang"
#include "me_surface_types.slang"

struct MESurface
{
    float3 baseColor;   // linear albedo
    float3 normalWS;    // normalized
    float metallic;
    float smoothness;
    float3 emission;    // linear, added on top
    float occlusion;    // ambient occlusion 0..1
    float alpha;
    MEBaseLight light;  // the light it brings along (meNoBaseLight() for most: me_baselight.slang)
#if ME_SURFACE_TYPE
    MESurfaceType type; // what its material type adds (me_surface_types.slang)
#endif
#if defined(ME_RELIEF) && ME_RELIEF
    float reliefSun;    // the main light that reaches it past its own relief (me_relief.slang)
#endif
};

// ------------------------------------------------------------------------------ light data
static const uint ME_LIGHT_POINT = 0;
static const uint ME_LIGHT_SPOT = 1;
static const uint ME_LIGHT_RECT = 2;         // area light, rectangle
static const uint ME_LIGHT_DISC = 3;         // area light, disc
static const uint ME_LIGHT_DIRECTIONAL = 4;  // extra directional lights (the first one is the main light)
static const uint ME_LIGHT_PROBE = 5;        // no light: a reflection probe (me_reflectionprobes.slang), first in every cluster
static const uint ME_LIGHT_DECAL = 6;        // no light: a decal (me_decals.slang), after the probes in every cluster

// Must match GpuLight in packages/me.render.universal/src/ClusteredForward.h.
struct MELight
{
    float4 positionRange;  // xyz = world position, w = range (0 for directional)
    float4 colorType;      // rgb = linear color * intensity, w = type (ME_LIGHT_*), its fraction: strength in the fog (meLightInFog)
    float4 directionCos;   // xyz = where the light points (spot / area / directional), w = cos(outer angle)
    float4 params;         // spot: x = cos(inner angle); area: x = half width (disc: radius), y = half height, z = two sided;
                           // point, spot, directional: y = the layer of its pattern + 1 (0: none; spot: negative = around it),
                           // z = directional: 1 / the pattern's size; w = its channel in the shadow masks of lightmaps (1-4, 0: none),
                           // -1: a Baked light that opaque surfaces take live in this view (meLightInBase)
    float4 right;          // area, patterns: xyz = right axis; w = shadow strength
    float4 up;             // area, patterns: xyz = up axis; w = first shadow view + 1 (0 = no shadows)
    // Reflection probes: positionRange = middle of the box, radius of what it reaches; colorType.x = its cube, y = intensity,
    // z = brightness adaptation; directionCos = where the picture was taken from the middle (along the axes), blend distance;
    // params = half the size, w = 1 box projection; right, up = axes, right.w = 1 fully shown (draw distance)
    // Decals: positionRange = middle and radius of the box; colorType.x = the record with its material, y = opacity (0..255)
    // x 65536 + layers 0-15, z = emission; directionCos = color, cosine of the steepest angle; params = half the size, the part
    // of the depth that fades; right, up = axes, right.w = layers 16-31 x 8 + what it changes (1 color, 2 normal, 4 smoothness)
};
float meLightInFog(MELight l) { const float part = frac(l.colorType.w); return part / (1.0 - part); }
bool meIsLight(MELight l) { return uint(l.colorType.w) < ME_LIGHT_PROBE; }
// While light is found with rays (RendererExtension::tracesLight), opaque surfaces take nothing from a bake, Baked lights reach
// them live. What is not opaque still has the bake as its base light, those lights in it.
bool meLightInBase(MELight l)
{
#if defined(ME_TRANSPARENT) && ME_TRANSPARENT
    return l.params.w < -0.5;
#else
    return false;
#endif
}

[[vk::binding(2, 0)]] StructuredBuffer<MELight> meLights;
[[vk::binding(3, 0)]] StructuredBuffer<uint2> meClusters;    // x = first index into meLightIndices, y = count
[[vk::binding(4, 0)]] StructuredBuffer<uint> meLightIndices;

// Extension lights: lights a renderer extension computes on the GPU and bins into the cluster grid itself
// (RendererExtension::lights, me/render/RendererExtension.h; today the particle lights of package me.vfx).
// Per cluster binStride uints: a count, then up to meFrame.extensionLights.y light indices.
[[vk::binding(18, 0)]] StructuredBuffer<MELight> meExtensionLights;
[[vk::binding(19, 0)]] StructuredBuffer<uint> meExtensionLightBins;

uint meGlobalLightCount() { return uint(meFrame.clusterGrid.w); }
bool meHasExtensionLights() { return meFrame.extensionLights.x > 0.5; }
uint meExtensionLightBinStride() { return uint(meFrame.extensionLights.y) + 1; }
// Extension light i of a cluster (its intensity pre-exposed like every other light's).
MELight meExtensionLight(uint cluster, uint i)
{
    MELight l = meExtensionLights[meExtensionLightBins[cluster * meExtensionLightBinStride() + 1 + i]];
    l.colorType.rgb *= meFrame.exposure.x;
    return l;
}
uint meExtensionLightCount(uint cluster)
{
    uint stride = meExtensionLightBinStride();
    return min(meExtensionLightBins[cluster * stride], stride - 1);
}
uint meLightCount() { return uint(meFrame.clusterDepth.z); }

// The cluster a world position falls in (both stages: works from the position alone).
uint meClusterIndex(float3 positionWS)
{
    uint3 grid = uint3(meFrame.clusterGrid.xyz);
    float4 clip = meWorldToClip(positionWS);
    float2 ndc = clip.xy / max(abs(clip.w), 1e-6) * sign(clip.w + 1e-12);
    float2 uv = saturate(ndc * 0.5 + 0.5);
    float depth = max(-meWorldToView(positionWS).z, 1e-4);
    int slice = int(floor(log(depth) * meFrame.clusterDepth.x + meFrame.clusterDepth.y));
    uint z = uint(clamp(slice, 0, int(grid.z) - 1));
    uint x = min(uint(uv.x * grid.x), grid.x - 1);
    uint y = min(uint(uv.y * grid.y), grid.y - 1);
    return (z * grid.y + y) * grid.x + x;
}

// ------------------------------------------------------------------------------ main light, ambient
// Main light (the scene's first DirectionalLight).
float3 meMainLightDirection() { return normalize(meFrame.sunDir.xyz); }  // towards the light
float3 meMainLightColor() { return meFrame.sunColor.rgb * meFrame.sunDir.w; }
// The main light is baked: surfaces have it in their base light (it still lights the sky, the clouds and water).
// ao.w: 1 baked, 0.25 baked, but opaque surfaces take it live (meLightInBase)
bool meMainLightInBase() { return meFrame.ao.w > 0.1; }
bool meMainLightBaked()
{
#if defined(ME_TRANSPARENT) && ME_TRANSPARENT
    return meMainLightInBase();
#else
    return meFrame.ao.w > 0.5;
#endif
}

// The sky (src/Sky.cpp): a prefiltered cubemap (one GGX roughness per mip), its irradiance as
// spherical harmonics, the aerial perspective volume. Placeholders when there is no sky.
[[vk::binding(10, 0)]] TextureCube<float4> meSkyCube;
[[vk::binding(11, 0)]] Texture2DArray<float4> meAerialPerspective;
[[vk::binding(12, 0)]] StructuredBuffer<float4> meSkyHarmonics;
[[vk::binding(13, 0)]] SamplerState meSkySampler;

[[vk::binding(15, 0)]] Texture2D<float4> meCloudShadowMap;
[[vk::binding(16, 0)]] Texture2D<float4> meAmbientOcclusionMap;  // GTAO of opaque surfaces: x = how open, y = view depth (white: none)
[[vk::binding(17, 0)]] Texture2D<float4> meReflectionsMap;       // screen-space reflections: hit uv (last frame), footprint, confidence
[[vk::binding(24, 0)]] Texture2D<float4> meReflectionHistory;    // last frame's color (pre-exposed, mips) the reflections read
[[vk::binding(20, 0)]] Texture2D<float4> meScreenShadowMap;      // main light: contact shadows (r: 1 lit, 0 shadowed; white: none)
// screen-space global illumination (shaders/ssgi.slang), at its low resolution:
[[vk::binding(21, 0)]] Texture2D<float4> meSsgiLight;   // luminance as spherical harmonics: L0, L1 (x, y, z)
// Co, Cg (L0), visibility (ambient occlusion; + ME_SSGI_COMPLETE where the base light is complete), view depth
[[vk::binding(22, 0)]] Texture2D<float4> meSsgiChroma;
// Two kinds of pixels share the map and are never mixed: most hold all the light from around them; those whose base light
// is complete (lightmaps) only what moving objects add to it, and in the visibility what they cover of it.
// (4: far above what one pixel's visibility can be. A single guided ray counts for up to 2, me.livelight csLiveTrace.)
static const float ME_SSGI_COMPLETE = 4.0;
bool meSsgiIsComplete(float visibility) { return visibility > 0.5 * ME_SSGI_COMPLETE + 0.5; }
[[vk::binding(23, 0)]] Texture2D<float4> meSsgiNormal;  // the normal (octahedral, rg), history (b: meSsgiHistoryFrames), luminance moment
#if ME_SSGI_LEDGES
// What the four texels around some pixels of a texel do not know: the light of a ledge narrower than it (csSsgiLedges). Three parts beside each
// other, each of the map's size: as meSsgiLight, as meSsgiChroma; the ledge's normal, w = how far there is one (0: none).
[[vk::binding(41, 0)]] Texture2D<float4> meSsgiLedges;
#endif
// The history length (frames) of meSsgiNormal.b; above it (b / 64) the frames since the pixel last saw a moving object.
float meSsgiHistoryFrames(float b) { return fmod(max(b, 0.0), 64.0); }
// The same light in the air, for transparent surfaces (shaders/ssgivolume.slang): cells over the screen, in slices that grow
// with the distance. The first half of its slices: rgb = the average light over all directions x known, a = known (0..1); the
// second half: the side it comes from (luminance, xyz), a = how open it is to the sky (0..1), both x known.
[[vk::binding(38, 0)]] Texture3D<float4> meGiVolume;
#if !ME_TIER_COMPAT
[[vk::binding(39, 0)]] Texture3D<float4> meMemoryLight;  // the memory of light's probes (me_lightmemory.slang), for leaves
[[vk::binding(40, 0)]] Texture3D<float4> meMemoryDistances;  // and how far they see
#endif
static const uint ME_GI_VOLUME_SLICES = 32;       // = kVolumeSlices in ScreenSpaceGI.cpp
static const float ME_GI_VOLUME_NEAR = 0.25;      // the view depth (m) of the first slice's middle
static const float ME_GI_VOLUME_PER_DOUBLE = 2.8; // slices per doubling of the depth: the last one's is about 540 m
float meGiVolumeDepth(float slice) { return ME_GI_VOLUME_NEAR * exp2(slice / ME_GI_VOLUME_PER_DOUBLE); }

// Main light shadow of an opaque surface from the screen (contact shadows, shaders/shadowfx.slang),
// strength applied: 1 = lit. Only for what the camera's depth buffer shows (not transparent surfaces).
float meScreenShadow(float3 positionWS)
{
#if ME_CONTACT_SHADOWS
    if (meFrame.screenShadows.x < 0.5)
        return 1.0;
    float4 clip = meWorldToClip(positionWS);
    float2 uv = clip.xy / max(clip.w, 1e-6) * 0.5 + 0.5;
    float s = meScreenShadowMap.SampleLevel(meSkySampler, uv, 0).r;
    return lerp(1.0, s, meFrame.shadowMain.y);
#else
    return 1.0;
#endif
}

bool meSkyLighting() { return meFrame.sky.x > 0.5; }

// How much sunlight the volumetric clouds let through to a point (1 = no clouds).
float meCloudShadow(float3 positionWS)
{
#if ME_CLOUD_SHADOWS
    if (meFrame.cloudShadow.x < 0.5)
        return 1.0;
    float3 l = meMainLightDirection();
    if (l.y <= 0.01)
        return 1.0;
    float3 q = positionWS + l * ((meFrame.cloudShadow2.x - positionWS.y) / l.y);
    float2 uv = (q.xz - meFrame.cloudShadow.yz) * meFrame.cloudShadow.w + 0.5;
    if (any(uv < 0.0) || any(uv > 1.0))
        return 1.0;
    return meCloudShadowMap.SampleLevel(meSkySampler, uv, 0).r;
#else
    return 1.0;
#endif
}

// Irradiance / pi from the sky's harmonics (L2), in the cube's units.
float3 meSkyIrradiance(float3 d)
{
    float3 r = meSkyHarmonics[0].rgb * 0.282095;
    r += meSkyHarmonics[1].rgb * (0.488603 * d.y);
    r += meSkyHarmonics[2].rgb * (0.488603 * d.z);
    r += meSkyHarmonics[3].rgb * (0.488603 * d.x);
    r += meSkyHarmonics[4].rgb * (1.092548 * d.x * d.y);
    r += meSkyHarmonics[5].rgb * (1.092548 * d.y * d.z);
    r += meSkyHarmonics[6].rgb * (0.315392 * (3.0 * d.z * d.z - 1.0));
    r += meSkyHarmonics[7].rgb * (1.092548 * d.x * d.z);
    r += meSkyHarmonics[8].rgb * (0.546274 * (d.x * d.x - d.y * d.y));
    return max(r, 0.0);
}

// Ambient light of the sky from a direction (what albedo is multiplied by), wherever the surface is (what reaches a
// surface: meBaseIrradiance): the sky's, or the AmbientLight's
// ground -> equator -> sky gradient.
float3 meAmbient(float3 n)
{
    if (meSkyLighting())
        return meSkyIrradiance(n) * meFrame.sky.w;
    float up = n.y;
    return up >= 0 ? lerp(meFrame.ambientEquator.rgb, meFrame.ambientSky.rgb, up)
                   : lerp(meFrame.ambientEquator.rgb, meFrame.ambientGround.rgb, -up);
}

// Radiance of the sky from a direction (its harmonics hold irradiance / pi: the cosine convolution of
// each band is undone), in the cube's units. Smooth (L2): what diffuse light needs, not a sky image.
float3 meSkyRadiance(float3 d)
{
    float3 r = meSkyHarmonics[0].rgb * 0.282095;
    r += 1.5 * (meSkyHarmonics[1].rgb * (0.488603 * d.y) + meSkyHarmonics[2].rgb * (0.488603 * d.z) + meSkyHarmonics[3].rgb * (0.488603 * d.x));
    r += 4.0 * (meSkyHarmonics[4].rgb * (1.092548 * d.x * d.y) + meSkyHarmonics[5].rgb * (1.092548 * d.y * d.z) +
                meSkyHarmonics[6].rgb * (0.315392 * (3.0 * d.z * d.z - 1.0)) + meSkyHarmonics[7].rgb * (1.092548 * d.x * d.z) +
                meSkyHarmonics[8].rgb * (0.546274 * (d.x * d.x - d.y * d.y)));
    return max(r, 0.0);
}

// The ambient light averaged over every direction (what isotropic scattering, e.g. fog, receives).
float3 meAmbientAverage()
{
    if (meSkyLighting())
        return meSkyHarmonics[0].rgb * (0.282095 * meFrame.sky.w);
    return (meFrame.ambientSky.rgb + 2.0 * meFrame.ambientEquator.rgb + meFrame.ambientGround.rgb) * 0.25;
}

// The sky reflected along r at a perceptual roughness (0..1).
float3 meReflection(float3 r, float perceptualRoughness)
{
    if (!meSkyLighting())
        return meAmbient(r);
    float mip = saturate(perceptualRoughness) * meFrame.sky.z;
    float3 sky = meSkyCube.SampleLevel(meSkySampler, r, mip).rgb;
    // volumetric clouds (csCloudAmbient): the sky seen through them, plus their own light, above the horizon
    float clouds = saturate(r.y * 4.0);
    float t = lerp(1.0, meSkyHarmonics[0].w, clouds);
    float3 cloudLight = float3(meSkyHarmonics[1].w, meSkyHarmonics[2].w, meSkyHarmonics[3].w) * clouds;
    return (sky * t + cloudLight) * meFrame.sky.y;
}

#include "me_reflectionprobes.slang"
#include "me_atmosphere.slang"
// Where a surface's light from its surroundings comes from: its own record, probes, the sky above.
#include "me_baselight.slang"
#include "me_probescreen.slang"

// The air between the camera and a point (physically based sky): color x transmittance +
// in-scattered light. Unchanged without an aerial perspective.
float3 meApplyAtmosphere(float3 color, float3 positionWS)
{
    float slices = meFrame.atmosphere.x;
    if (slices < 0.5)
        return color;
    float4 clip = mul(meViewProjMatrix(), float4(positionWS, 1.0));
    float2 uv = clip.xy / max(clip.w, 1e-6) * 0.5 + 0.5;
    float km = length(positionWS - meFrame.cameraPos.xyz) * 1e-3 * meFrame.atmosphere.w;
    float f = km / (meFrame.atmosphere.y / slices) - 1.0;
    float4 ap;
    if (f < 0.0)
    {
        float4 first = meAerialPerspective.SampleLevel(meSkySampler, float3(uv, 0), 0);
        float w = atmFirstSlice(km, meFrame.atmosphere.y / slices);
        ap = float4(first.rgb * w, lerp(1.0, first.a, w));
    }
    else
    {
        f = min(f, slices - 1.0);
        float s0 = floor(f);
        ap = lerp(meAerialPerspective.SampleLevel(meSkySampler, float3(uv, s0), 0),
                  meAerialPerspective.SampleLevel(meSkySampler, float3(uv, min(s0 + 1.0, slices - 1.0)), 0), f - s0);
    }
    return color * ap.a + ap.rgb * meFrame.atmosphere.z;
}

// ------------------------------------------------------------------------------ BRDF
float meD_GGX(float NdotH, float a2)
{
    float d = (NdotH * a2 - NdotH) * NdotH + 1.0;
    return a2 / (ME_PI * d * d + 1e-7);
}
float meV_SmithGGXCorrelated(float NdotV, float NdotL, float a)
{
    float lv = NdotL * (NdotV * (1.0 - a) + a);
    float ll = NdotV * (NdotL * (1.0 - a) + a);
    return 0.5 / max(lv + ll, 1e-5);
}
float3 meF_Schlick(float3 f0, float VdotH)
{
    float f = pow(1.0 - VdotH, 5.0);
    return f0 + (1.0 - f0) * f;
}
// Split-sum environment BRDF approximation (Karis, "Physically Based Shading on Mobile").
float3 meEnvBRDF(float3 f0, float roughness, float NdotV)
{
    const float4 c0 = float4(-1, -0.0275, -0.572, 0.022);
    const float4 c1 = float4(1, 0.0425, 1.04, -0.04);
    float4 r = roughness * c0 + c1;
    float a004 = min(r.x * r.x, exp2(-9.28 * NdotV)) * r.x + r.y;
    float2 ab = float2(-1.04, 1.04) * a004 + r.zw;
    return f0 * ab.x + ab.y;
}

// What every light needs to know about the shaded surface.
struct MEBrdf
{
    float3 n;
    float3 v;
    float NdotV;
    float3 diffuseColor;
    float3 f0;
    float perceptual;  // perceptual roughness
    float a;           // roughness
#if ME_SURFACE_TYPE
    MEBrdfType type;
#endif
};

MEBrdf meBrdf(MESurface s, float3 viewDirWS)
{
    MEBrdf b;
    b.n = s.normalWS;
    b.v = viewDirWS;
    b.NdotV = max(abs(dot(b.n, b.v)), 1e-4);
    b.perceptual = clamp(1.0 - s.smoothness, 0.045, 1.0);
    b.a = b.perceptual * b.perceptual;
    float metallic = saturate(s.metallic);
    b.f0 = lerp(float3(0.04, 0.04, 0.04), s.baseColor, metallic);
    b.diffuseColor = s.baseColor * (1.0 - metallic);
#if ME_SURFACE_TYPE
    meTypeBrdf(s, b);
#endif
    return b;
}

// Light arriving from direction l (towards the light) with the given radiance. Intensity 1 =
// albedo at full light, as in most engines (no 1/PI on diffuse). specularL / specularA: the
// direction and (widened) roughness used for the highlight (area lights use a representative point).
float3 meDirect(MEBrdf b, float3 l, float3 specularL, float specularA, float specularNorm, float3 radiance)
{
    float NdotL = saturate(dot(b.n, l));
    float3 h = normalize(specularL + b.v);
    float NdotH = saturate(dot(b.n, h));
    float VdotH = saturate(dot(b.v, h));
    float specNdotL = saturate(dot(b.n, specularL));
    float3 F = meF_Schlick(b.f0, VdotH);
    float3 specular = meD_GGX(NdotH, specularA * specularA) * meV_SmithGGXCorrelated(b.NdotV, specNdotL, specularA) * F * ME_PI * specularNorm;
    return (b.diffuseColor * (1.0 - F) * NdotL + specular * specNdotL) * radiance;
}

// Smooth window so a light reaches exactly zero at its range (Karis, "Real Shading in UE4").
float meRangeWindow(float distanceSq, float range)
{
    float r = distanceSq / max(range * range, 1e-6);
    float w = saturate(1.0 - r * r);
    return w * w;
}

// Closest point to p on an area light (rectangle or disc).
float3 meClosestOnArea(MELight light, float3 p)
{
    float3 c = light.positionRange.xyz;
    float3 d = p - c;
    float x = dot(d, light.right.xyz);
    float y = dot(d, light.up.xyz);
    if (uint(light.colorType.w) == ME_LIGHT_DISC)
    {
        float2 q = float2(x, y);
        float len = length(q);
        if (len > light.params.x)
            q *= light.params.x / len;
        return c + light.right.xyz * q.x + light.up.xyz * q.y;
    }
    return c + light.right.xyz * clamp(x, -light.params.x, light.params.x) + light.up.xyz * clamp(y, -light.params.y, light.params.y);
}

// What one light delivers to a surface point.
struct MELightSample
{
    float3 l;          // towards the light (diffuse)
    float3 specularL;  // towards the highlight (area lights: representative point)
    float specularA;   // roughness for the highlight (widened by the light's size)
    float specularNorm;
    float3 radiance;   // color * intensity * attenuation (0: not lit)
};

// One light of the list (point / spot / area / extra directional) at a surface point.
// What the pattern of a point, spot or directional light lets through at p (me_lightpatterns.slang).
float3 meLightPattern(MELight light, float3 p)
{
    float layer = abs(light.params.y) - 1.0;
    if (!meUsesLightPatterns || layer < -0.5)
        return 1.0;
    float3 d = p - light.positionRange.xyz;
    uint type = uint(light.colorType.w);
    float3 forward = light.directionCos.xyz;
    if (type == ME_LIGHT_DIRECTIONAL)
        return meParallelPattern(layer, light.params.z, light.right.xyz, light.up.xyz, d, p);
    if (type == ME_LIGHT_POINT)
        return meRoundPattern(layer, -light.up.xyz, light.right.xyz, forward, d, p);
    if (light.params.y < 0.0)
        return meRoundPattern(layer, forward, light.right.xyz, light.up.xyz, d, p);
    float cosOuter = max(light.directionCos.w, 0.02);  // (a picture cannot be spread over half the world)
    return meConePattern(layer, forward, light.right.xyz, light.up.xyz, sqrt(1.0 - cosOuter * cosOuter) / cosOuter, d, p);
}

MELightSample meSampleLight(MEBrdf b, MELight light, float3 p)
{
    MELightSample o;
    o.specularA = b.a;
    o.specularNorm = 1.0;
    o.radiance = 0;
    uint type = uint(light.colorType.w);
    float3 color = light.colorType.rgb;
    if (type == ME_LIGHT_DIRECTIONAL)
    {
        o.l = -light.directionCos.xyz;
        o.specularL = o.l;
        o.radiance = color * meLightPattern(light, p);
        return o;
    }
    float range = light.positionRange.w;
    float3 fromCenter = p - light.positionRange.xyz;
    if (type == ME_LIGHT_RECT || type == ME_LIGHT_DISC)
    {
        float3 facing = light.directionCos.xyz;
        float3 q = meClosestOnArea(light, p);
        float3 toLight = q - p;
        float d2 = max(dot(toLight, toLight), 1e-6);
        o.l = toLight * rsqrt(d2);
        o.specularL = o.l;
        bool twoSided = light.params.z > 0.5;
        // one-sided lights only shine forward
        if (!twoSided && dot(fromCenter, facing) <= 0)
            return o;
        float cosLight = dot(-o.l, facing);
        cosLight = twoSided ? abs(cosLight) : saturate(cosLight);
        float atten = meRangeWindow(dot(fromCenter, fromCenter), range) / (d2 + 1.0) * cosLight;
        // highlight: where the reflection ray hits the light's plane, clamped to the shape
        float3 r = reflect(-b.v, b.n);
        float3 specP = q;
        float denom = dot(r, facing);
        if (abs(denom) > 1e-4)
        {
            float t = dot(light.positionRange.xyz - p, facing) / denom;
            if (t > 0)
                specP = meClosestOnArea(light, p + r * t);
        }
        float3 toSpec = specP - p;
        float specD = max(length(toSpec), 1e-4);
        o.specularL = toSpec / specD;
        float size = max(light.params.x, light.params.y);
        o.specularA = saturate(b.a + size / (2.0 * specD));
        o.specularNorm = (b.a / o.specularA) * (b.a / o.specularA);
        o.radiance = color * atten;
        return o;
    }
    float3 toLight = -fromCenter;
    float d2 = max(dot(toLight, toLight), 1e-4);
    o.l = toLight * rsqrt(d2);
    o.specularL = o.l;
    float atten = meRangeWindow(d2, range) / d2;
    if (type == ME_LIGHT_SPOT)
    {
        float cosAngle = dot(-o.l, light.directionCos.xyz);
        float cosOuter = light.directionCos.w, cosInner = light.params.x;
        float s = saturate((cosAngle - cosOuter) / max(cosInner - cosOuter, 1e-4));
        atten *= s * s;
    }
    o.radiance = color * atten;
    if (atten > 0.0)
        o.radiance *= meLightPattern(light, p);
    return o;
}

// How much of a point / spot / area light reaches p: 1 = lit, 0 = in shadow (strength applied).
// mask: the surface's shadow mask (meBaseShadowMask), for lights that have no shadow map in this frame.
float meLocalLightShadow(MELight light, float3 p, float3 n, float4 mask)
{
    uint first = uint(light.up.w);
    if (first == 0)
        return lerp(1.0, meMaskChannel(mask, light.params.w), light.right.w);
    float3 d = p - light.positionRange.xyz;
    uint view = first - 1;
    if (uint(light.colorType.w) != ME_LIGHT_SPOT)
        view += meCubeFace(d);  // point and area lights: six tiles, one per cube face
    float s = meShadowViewSample(view, p, n, length(d));
    return lerp(1.0, s, light.right.w);
}

float meLocalLightShadow(MELight light, float3 p, float3 n) { return meLocalLightShadow(light, p, n, float4(1, 1, 1, 1)); }

float3 meShadeLight(MEBrdf b, MELight light, float3 p, float4 mask)
{
    if (meLightInBase(light))
        return 0;
    MELightSample s = meSampleLight(b, light, p);
    if (all(s.radiance <= 0))
        return 0;
#if ME_SURFACE_TYPE
    if (!meTypeLit(b, s.l))
        return 0;
    float3 place = p, n;
    meTypeShadowPlace(b, s.l, place, n);
    s.radiance *= meLocalLightShadow(light, place, n, mask);
    return meTypeLight(b, light, s, p);
#else
    // turned away from it: nothing to light, so no shadow to look up (an area light's highlight has a direction of its own)
    if (max(dot(b.n, s.l), dot(b.n, s.specularL)) <= 0)
        return 0;
    s.radiance *= meLocalLightShadow(light, p, b.n, mask);
    return meDirect(b, s.l, s.specularL, s.specularA, s.specularNorm, s.radiance);
#endif
}

// Sum of every point / spot / area / extra directional light at a surface point.
float3 meAdditionalLights(MEBrdf b, float3 positionWS, float4 mask)
{
    float3 sum = 0;
    uint globals = meGlobalLightCount();
    for (uint i = 0; i < globals; ++i)
        sum += meShadeLight(b, meLights[i], positionWS, mask);
    bool extensions = meHasExtensionLights();
    if (meLightCount() > globals || extensions)
    {
        uint index = meClusterIndex(positionWS);
        uint2 cluster = meLightCount() > globals ? meClusters[index] : uint2(0, 0);
        for (uint i = 0; i < cluster.y; ++i)
        {
            MELight light = meLights[meLightIndices[cluster.x + i]];
            if (meIsLight(light))
                sum += meShadeLight(b, light, positionWS, mask);
        }
        if (extensions)
        {
            uint n = meExtensionLightCount(index);
            for (uint i = 0; i < n; ++i)
                sum += meShadeLight(b, meExtensionLight(index, i), positionWS, mask);
        }
    }
    return sum;
}
float3 meAdditionalLights(MEBrdf b, float3 positionWS) { return meAdditionalLights(b, positionWS, float4(1, 1, 1, 1)); }

// Diffuse-only light of the additional lights (shader graph nodes, toon shading):
// sum of light color * attenuation * N.L, and the same without N.L (for custom ramps).
void meAdditionalLightsDiffuse(float3 positionWS, float3 normalWS, out float3 lit, out float3 radiance)
{
    MEBrdf b;
    b.n = normalize(normalWS);
    b.v = b.n;
    b.NdotV = 1;
    b.diffuseColor = 1;
    b.f0 = 0;
    b.perceptual = 1;
    b.a = 1;
    lit = 0;
    radiance = 0;
    uint globals = meGlobalLightCount();
    for (uint i = 0; i < globals; ++i)
    {
        if (meLightInBase(meLights[i]))
            continue;
        MELightSample s = meSampleLight(b, meLights[i], positionWS);
        lit += s.radiance * saturate(dot(b.n, s.l));
        radiance += s.radiance;
    }
    if (meLightCount() > globals)
    {
        uint2 cluster = meClusters[meClusterIndex(positionWS)];
        for (uint i = 0; i < cluster.y; ++i)
        {
            MELight light = meLights[meLightIndices[cluster.x + i]];
            if (!meIsLight(light) || meLightInBase(light))
                continue;
            MELightSample s = meSampleLight(b, light, positionWS);
            if (any(s.radiance > 0))
                s.radiance *= meLocalLightShadow(light, positionWS, b.n);
            lit += s.radiance * saturate(dot(b.n, s.l));
            radiance += s.radiance;
        }
    }
    if (meHasExtensionLights())
    {
        uint index = meClusterIndex(positionWS);
        uint n = meExtensionLightCount(index);
        for (uint i = 0; i < n; ++i)
        {
            MELightSample s = meSampleLight(b, meExtensionLight(index, i), positionWS);
            lit += s.radiance * saturate(dot(b.n, s.l));
            radiance += s.radiance;
        }
    }
}

// Lit shading of one pixel, in linear color.
// ------------------------------------------------------------------------------ indirect diffuse light
bool meSsgiEnabled() { return meFrame.ssgi.x > 0.5; }

// What a live GI method knows about the light at a place in the air (the grid of shaders/ssgivolume.slang), for what baked light
// and light probes do not know about it: transparent surfaces, and the fog (ME_AIR_LIGHT 1).
#ifndef ME_AIR_LIGHT
#if defined(ME_TRANSPARENT) && ME_TRANSPARENT
#define ME_AIR_LIGHT 1
#else
#define ME_AIR_LIGHT 0
#endif
#endif
#if ME_AIR_LIGHT && !ME_TIER_COMPAT
bool meHasGiVolume() { return meFrame.ssgi.x > 1.5; }
// Where the grid holds a place's average light over all directions x known (pre-exposed; a = known, 0..1); the side it comes from is
// half the grid further.
float3 meGiVolumeCoord(float3 positionWS)
{
    const float4 clip = meWorldToClip(positionWS);
    const float slices = float(ME_GI_VOLUME_SLICES);
    const float slice = clamp(log2(max(clip.w, 1e-3) / ME_GI_VOLUME_NEAR) * ME_GI_VOLUME_PER_DOUBLE + 0.5, 0.5, slices - 0.5);
    return float3(clip.xy / max(clip.w, 1e-6) * 0.5 + 0.5, slice / (2.0 * slices));
}
void meAddGiVolume(inout MEBasePlace place, float3 positionWS)
{
    if (!meHasGiVolume() || place.probes.weight > 0.999)
        return;
#if ME_OBJECT_LIGHT
    if (meHasLightRecord(place.light))
        return;
#endif
    const float3 uvw = meGiVolumeCoord(positionWS);
    const float4 even = meGiVolume.SampleLevel(meSkySampler, uvw, 0);
    const float3 lean = meGiVolume.SampleLevel(meSkySampler, uvw + float3(0, 0, 0.5), 0).xyz;
    const float share = (1.0 - place.probes.weight) * meFrame.exposure.y;  // (probes are in nits)
    const float3 color = even.rgb / max(meLuminance(even.rgb), 1e-6) * share;
    place.probes.l0 += even.rgb * share;
    place.probes.l1x += color * lean.x;
    place.probes.l1y += color * lean.y;
    place.probes.l1z += color * lean.z;
    place.probes.weight += (1.0 - place.probes.weight) * even.a;
}
#else
bool meHasGiVolume() { return false; }
void meAddGiVolume(inout MEBasePlace place, float3 positionWS) {}
#endif

// The light in the air at a place, from its surroundings: light probes first, then what a live GI method found on the surfaces near
// it, then the sky.
struct MEAirLight
{
    float3 average;  // over every direction (pre-exposed)
    float open;      // 0..1: how much of the sky's light gets there (1 where nothing knows the place)
};
MEAirLight meAirLight(float3 positionWS)
{
    const float3 sky = meAmbientAverage();
    const float bright = max(meLuminance(sky), 1e-9);
    const MEProbeSample s = meProbesAt(positionWS, 0.0);
    MEAirLight air;
    air.average = s.l0 * meFrame.exposure.x;
    air.open = min(meLuminance(air.average) / bright, s.weight);
    float rest = 1.0 - s.weight;
#if ME_AIR_LIGHT && !ME_TIER_COMPAT
    if (rest > 0.001 && meHasGiVolume())
    {
        const float3 uvw = meGiVolumeCoord(positionWS);
        const float4 even = meGiVolume.SampleLevel(meSkySampler, uvw, 0);
        if (even.a > 0.001)
        {
            // What the surfaces near it receive tells how open the place is. (Not how they look: air beside a dark house in a field
            // is as bright as anywhere in the field, the house is only a small part of what is around it.)
            const float open = saturate(meGiVolume.SampleLevel(meSkySampler, uvw + float3(0, 0, 0.5), 0).a / even.a);
            air.average += rest * lerp(even.rgb, sky * even.a, open * open);
            air.open += rest * even.a * open;
            rest *= 1.0 - even.a;
        }
    }
#endif
    air.average += sky * rest;
    air.open += rest;
    return air;
}

// Leaves (the material type) get their light from what is known about the place in the world, light probes and screen-space GI's memory
// of light, not from its picture: that has one texel for many leaves, and in motion every frame another leaf, or the wall behind them.
#if ME_SURFACE_TYPE == ME_SURFACE_LEAVES && !ME_TIER_COMPAT && !(defined(ME_TRANSPARENT) && ME_TRANSPARENT)
#define ME_LEAF_LIGHT 1
#else
#define ME_LEAF_LIGHT 0
#endif
#if ME_LEAF_LIGHT
struct MELeafLight
{
    float known;       // 0..1: how far this replaces the picture's light
    float3 diffuse;    // / pi, pre-exposed
    float4 sh;         // the same as harmonics (as meSsgiSample's)
    float2 cocg;
    float visibility;
};
MELeafLight meLeafLight(MEBasePlace place, float3 positionWS, float3 normalWS)
{
    MELeafLight leaf;
    leaf.known = 0.0;
    leaf.diffuse = 0.0;
    leaf.sh = 0.0;
    leaf.cocg = 0.0;
    leaf.visibility = 1.0;
    if (meFrame.lightMemory.w <= 0.0 || meFrame.lightMemoryCorner[0].w > 0.5 || meBaseComplete(place.light))
        return leaf;
    const float rest = 1.0 - place.probes.weight;
    if (rest > 0.001)
    {
        const MEMemorySample m = meMemoryAt(meFrame.lightMemoryCorner, meFrame.lightMemory.w, meMemoryLight, meMemoryDistances, positionWS + meFrame.lightMemory.xyz, 0.0);
        const float share = saturate(m.known);
        const float trust = share * rest;
        const float scale = rest * meFrame.ssgi.y;
        const float3 average = max(meYCoCgToRgb(float3(m.light.x, m.chroma)), 0.0) * (0.282095 * scale);
        const float3 color = average / max(meLuminance(average), 1e-9) * (0.488603 * 2.0 / 3.0 * scale);
        place.probes.l0 += average;
        place.probes.l1x += color * m.light.y;
        place.probes.l1y += color * m.light.z;
        place.probes.l1z += color * m.light.w;
        place.probes.weight += trust;
    }
    leaf.known = place.probes.weight;
    if (leaf.known <= 0.001)
        return leaf;
    const float scale = meFrame.exposure.x / leaf.known;
    leaf.diffuse = meProbeIrradiance(place.probes, normalWS) * scale;
    const float3 ycc = meRgbToYCoCg(place.probes.l0) * (scale / 0.282095);
    leaf.sh = float4(ycc.x, float3(meLuminance(place.probes.l1x), meLuminance(place.probes.l1y), meLuminance(place.probes.l1z)) * (scale * 1.5 / 0.488603));
    leaf.cocg = ycc.yz;
    leaf.visibility = saturate(meLuminance(place.probes.l0) * scale / max(meLuminance(meAmbientAverage()), 1e-9));
    return leaf;
}
#endif
// The light on the other side of something thin (/ pi, pre-exposed), and how far it is known (w: 0..1), from the memory of light: of the
// probes around the place, those behind it. normal: of its shape, on the side that is seen. n: with the bumps.
float4 meLightBehind(float3 positionWS, float3 normal, float3 n)
{
#if ME_LEAF_LIGHT
    if (meFrame.lightMemory.w <= 0.0)
        return 0.0;
    const MEMemorySample m = meMemoryAt(meFrame.lightMemoryCorner, meFrame.lightMemory.w, meMemoryLight, meMemoryDistances, positionWS + meFrame.lightMemory.xyz, -normal);
    const float known = saturate(m.known);
    if (known <= 0.001)
        return 0.0;
    const float light = max(0.282095 * m.light.x - 0.488603 * 2.0 / 3.0 * dot(m.light.yzw, n), 0.0);
    const float3 color = max(meYCoCgToRgb(float3(light, m.chroma * (light / max(m.light.x, 1e-6)))), 0.0);
    return float4(color * (meFrame.ssgi.y * meFrame.exposure.x / known), known);
#else
    return 0.0;
#endif
}

#if ME_SSGI_NORMALS
// The light of a place none of the four texels around it faces like, from texels further along the grid that do: the sum of theirs (the visibility
// without ME_SSGI_COMPLETE), returned: of their weights. inside: where between the four it is.
float meSsgiAlong(int2 texel, float2 inside, float depth, float3 normalWS, bool complete, out float4 sh, out float3 cocgVis)
{
    const int2 size = int2(meFrame.ssgi.zw);
    float along = 0.0;
    sh = 0.0;
    cocgVis = 0.0;
    for (int k = 0; k < 32; ++k)
    {
        const int far = (k & 7) - 3;
        const int2 q = texel + (k < 16 ? int2(far, k >> 3) : int2((k >> 3) - 2, far));
        if (any(q < 0) || any(q >= size))
            continue;
        const float alike = smoothstep(0.7, 0.95, dot(normalWS, meOctDecode(meSsgiNormal.Load(int3(q, 0)).xy)));
        const float way = saturate(1.0 - length(float2(q - texel) - inside) / 5.0);
        if (alike * way <= 0.0)
            continue;
        const float4 b = meSsgiChroma.Load(int3(q, 0));
        if (meSsgiIsComplete(b.z) != complete)
            continue;
        const float w = alike * way * way * way * exp(-abs(depth - b.w) / max(depth, 1e-3) * 10.0);
        sh += meSsgiLight.Load(int3(q, 0)) * w;
        cocgVis += float3(b.xy, complete ? b.z - ME_SSGI_COMPLETE : b.z) * w;
        along += w;
    }
    return along;
}
#endif

// The screen-space GI of a point, upsampled from its low resolution: the 4 texels around the point
// weighted bilinearly x by depth (the point's own view depth against each texel's) x by normal; when
// none matches (a thin object only the full resolution sees), the texel of the nearest depth.
// sh: luminance harmonics (L0, L1), cocgVis: chroma (L0) and visibility. complete: this surface's base light is
// (meBaseComplete); only texels of its kind count. False: there is none.
// surface: the normal the light was collected for (without the normal map); 0 where it is not known (a tier without the texture).
bool meSsgiSample(float3 positionWS, float3 normalWS, bool complete, out float4 sh, out float3 cocgVis, out float3 surface)
{
    float4 clip = meWorldToClip(positionWS);
    float2 uv = clip.xy / max(clip.w, 1e-6) * 0.5 + 0.5;
    float depth = clip.w;
    float2 size = meFrame.ssgi.zw;
    int2 texel;
    float4 bilinear;
    meScreenBilinearLow(uv, meFrame.screen.xy, round(meFrame.screen.x / max(size.x, 1.0)), texel, bilinear);
    sh = 0;
    cocgVis = 0;
    float weights = 0.0, total = 0.0, nearest = 1e30;
    float4 nearestSh = 0;
    float3 nearestCocg = float3(0, 0, 1), nearestNormal = 0;
    surface = 0;
    float front = 0.0;  // the light from in front of each texel's own surface
    float same = 0.0;   // how much of the weights is on texels that face this way
    for (int i = 0; i < 4; ++i)
    {
        int2 q = clamp(texel + ME_SCREEN_TAP[i], int2(0, 0), int2(size) - 1);
        float4 a = meSsgiLight.Load(int3(q, 0));
        float4 b = meSsgiChroma.Load(int3(q, 0));
        if (meSsgiIsComplete(b.z) != complete)
            continue;
        if (complete)
            b.z -= ME_SSGI_COMPLETE;
#if ME_SSGI_NORMALS
        float3 normal = meOctDecode(meSsgiNormal.Load(int3(q, 0)).xy);
#else
        float3 normal = normalWS;  // (told apart by depth alone)
#endif
        // (the point's normal has the bumps of its normal map, the texel's has not: only surfaces that face elsewhere count less)
        float near = (bilinear[i] + 1e-4) * exp(-abs(depth - b.w) / max(depth, 1e-3) * 40.0);
        // (Next to nothing where there is another: the side of a pillar in the sun has a thousand times the light of the one in the shade,
        // and it comes from behind that. A twentieth of it was enough for a black line along the edge, as wide as a texel)
        float w = near * max(smoothstep(0.0, 0.7, dot(normalWS, normal)), 2e-4);
        weights += near;
        same += near * smoothstep(0.7, 0.95, dot(normalWS, normal));
        sh += a * w;
        front += dot(a.yzw, normal) * w;
        cocgVis += b.xyz * w;
        surface += normal * w;
        total += w;
        float dz = abs(b.w - depth);
        if (dz < nearest)
        {
            nearest = dz;
            nearestSh = a;
            nearestCocg = b.xyz;
            nearestNormal = normal;
        }
    }
    if (weights > 1e-3)
    {
#if ME_SSGI_NORMALS
        // (light of both sides of an edge must not come from behind what lies between them: meScreenCarryLight, for all four at once)
        const float3 middle = normalize(surface + float3(0, 1e-6, 0));
        sh.yzw += middle * max(min(front, 0.4 * sh.x) - dot(sh.yzw, middle), 0.0);
        // The top of a ledge, a window's frame: narrower than a texel, and where none of the four lies on it they face elsewhere. Their light,
        // asked for this side, comes from behind it: a black line along every such edge. It gets as much as they do...
        const float strange = 1.0 - smoothstep(0.001, 0.02, total / weights);
        sh.yzw = lerp(sh.yzw, normalWS * max(front, 0.0), strange);
        surface = lerp(surface, normalWS * total, strange);
        // ... unless a texel further along the ledge lies on it, and knows what light there is on this side. (Without those the ledge was
        // dashed: a texel of its own here, none there.)
        const float missing = 1.0 - smoothstep(0.05, 0.3, same / weights);
        [branch]
        if (missing > 0.0)
        {
            float4 alongSh = 0.0;
            float3 alongCocg = 0.0;
            float along = 0.0;
            const float2 inside = float2(bilinear.y + bilinear.w, bilinear.z + bilinear.w);  // (where between the four)
#if ME_SSGI_LEDGES
            // (asked once for a texel, csSsgiLedges: in here every pixel of a group waited for the few on a ledge)
            for (int k = 0; k < 4; ++k)
            {
                const int2 q = clamp(texel + ME_SCREEN_TAP[k], int2(0, 0), int2(size) - 1);
                const float4 its = meSsgiLedges.Load(int3(q.x + 2 * int(size.x), q.y, 0));
                const float alike = its.w * smoothstep(0.7, 0.95, dot(normalWS, its.xyz));
                if (alike <= 0.0)
                    continue;
                const float4 b = meSsgiLedges.Load(int3(q.x + int(size.x), q.y, 0));
                if (meSsgiIsComplete(b.z) != complete)
                    continue;
                const float w = alike * (bilinear[k] + 0.02) * exp(-abs(depth - b.w) / max(depth, 1e-3) * 10.0);
                alongSh += meSsgiLedges.Load(int3(q, 0)) * w;
                alongCocg += float3(b.xy, complete ? b.z - ME_SSGI_COMPLETE : b.z) * w;
                along += w;
            }
#else
            along = meSsgiAlong(texel, inside, depth, normalWS, complete, alongSh, alongCocg);
#endif
            const float known = missing * smoothstep(0.0, 0.01, along);
            sh = lerp(sh, alongSh * (total / max(along, 1e-6)), known);
            cocgVis = lerp(cocgVis, alongCocg * (total / max(along, 1e-6)), known);
            surface = lerp(surface, normalWS * total, known);
        }
#endif
        sh /= total;
        cocgVis /= total;
    }
    else
    {
        sh = nearestSh;
        cocgVis = nearestCocg;
        surface = nearestNormal;
    }
#if ME_SSGI_NORMALS
    surface = normalize(surface + float3(0, 1e-6, 0));
#else
    surface = 0;
#endif
    return nearest < 1e30;
}

// The screen-space GI harmonics evaluated in a direction through a lobe whose band-1 factor is a1: 2 / 3 is the
// cosine lobe (irradiance / pi: what albedo is multiplied by, for a normal), 1 the radiance itself (a mirror's
// reflection direction); rougher reflections in between. Luminance from L1, chroma as a fraction of the average
// luminance. L1 is shortened to at most Y0 / (a1 Y1) L0 (0.866 L0 for the cosine lobe): the result is then >= 0 in
// every direction. (Unbounded, light from one side made the opposite side negative, clamped to black: black specks
// where the upsampling or a normal map turned a normal away, and black blotches in dark, noisy corners.)
float3 meSsgiEvaluate(float4 sh, float2 cocg, float3 dir, float a1)
{
    float l0 = max(sh.x, 0.0);
    float3 l1 = sh.yzw;
    float l1Length = length(l1);
    float maxLength = 0.577350 / a1 * l0;
    if (l1Length > maxLength)
        l1 *= maxLength / max(l1Length, 1e-8);
    float y = max(0.282095 * l0 + a1 * 0.488603 * dot(l1, dir), 0.0);
    float2 chroma = sh.x > 1e-6 ? cocg / sh.x : float2(0, 0);
    return max(meYCoCgToRgb(float3(y, chroma * y)), 0.0);
}
// What a surface with normal n receives (/ pi).
//
// All of the light was collected in the hemisphere over one normal, `surface`. For a surface that has it the answer needs no
// approximation: the received light is the average of light x direction, which band 1 is, times the normal. For another normal (a
// normal map) that is scaled by meSsgiShape's change from the one to the other. (The bands alone, kept from going below zero,
// took any light for one from a whole hemisphere: a surface facing a small bright thing got half of its light, and one it only
// grazes too much.)
//
// The shape: r says how narrow the light is: 0 the same from everywhere, 0.5 a whole hemisphere, 1 a single direction. Up to
// 0.5 the two bands describe it (1 + 2 r cos); a narrower light goes over to the cosine itself (4 max(cos, 0)).
float meSsgiShape(float4 sh, float3 n)
{
    float l1Length = length(sh.yzw);
    float cosine = l1Length > 1e-8 ? dot(sh.yzw, n) / l1Length : 0.0;
    float r = min(l1Length / (1.732051 * max(sh.x, 1e-8)), 1.0);
    return max(lerp(1.0 + 2.0 * min(r, 0.5) * cosine, 4.0 * max(cosine, 0.0), saturate(2.0 * r - 1.0)), 0.0);
}
float3 meSsgiIrradiance(float4 sh, float2 cocg, float3 n, float3 surface)
{
    if (sh.x <= 1e-8)
        return 0.0;
    float shape = meSsgiShape(sh, n);
    if (dot(surface, surface) > 0.5)
        shape = 2.309401 * max(dot(sh.yzw, surface), 0.0) / sh.x * min(shape / max(meSsgiShape(sh, surface), 0.05), 4.0);
    float y = 0.282095 * sh.x * shape;
    return max(meYCoCgToRgb(float3(y, cocg / sh.x * y)), 0.0);
}
float3 meSsgiIrradiance(float4 sh, float2 cocg, float3 n) { return meSsgiIrradiance(sh, cocg, n, float3(0, 0, 0)); }
// The light reflected toward a reflection direction r by a surface of roughness (GGX alpha) roughness: mirror-like
// smooth surfaces see the radiance, rough ones the irradiance-like average.
float3 meSsgiReflection(float4 sh, float2 cocg, float3 r, float roughness)
{
    return meSsgiEvaluate(sh, cocg, r, lerp(1.0, 2.0 / 3.0, saturate(roughness)));
}

// The plane of the triangle a pixel shows, toward the viewer (v: the way to it). 0 where no triangle is known: a graph may light
// a surface in the vertex stage too, which has no derivatives.
float3 meFacetNormal(float3 positionWS, float3 v)
{
    __stage_switch
    {
    case fragment:
        float3 plane = cross(ddx(positionWS), ddy(positionWS));
        plane *= rsqrt(max(dot(plane, plane), 1e-30));
        return dot(plane, v) < 0.0 ? -plane : plane;
    default:
        return 0.0;
    }
}

// The normal that says where a surface asks for its base light (meBasePlace): which side of a wall or a cloth it is on is a matter of
// its shape. A normal map may bend it a little (11 degrees, as much as the triangles of a smooth shape differ from it), no more:
// else single threads of a curtain take their light from its other side, all or nothing.
float3 mePlaceNormal(float3 facet, float3 n, float3 v)
{
    const float up = dot(facet, n);
    if (dot(facet, facet) < 0.5)  // (no triangle known)
        return n;
    if (dot(facet, v) < 0.2 && up < 0.5)  // the edge of something, in the deferred pass: its plane reaches to what is behind it
        return v;
    const float3 bend = n - facet * up;
    const float side = length(bend);
    return normalize(facet + bend * (min(side / max(up, 1e-3), 0.2) / max(side, 1e-6)));
}

// What a surface's place knows (meBasePlace), the light probes' answer from the screen where it is there (me_probescreen.slang).
// ME_PROBE_SCREEN 0: not for shaders whose places are not on the screen.
#ifndef ME_PROBE_SCREEN
#define ME_PROBE_SCREEN (!(defined(ME_TRANSPARENT) && ME_TRANSPARENT) && !ME_TIER_COMPAT)
#endif
MEBasePlace meSeenPlace(MEBaseLight light, float3 positionWS, float3 placeNormal)
{
#if ME_PROBE_SCREEN
    if (meProbesOnScreen())
    {
#if ME_OBJECT_LIGHT
        if (!meHasLightRecord(light))
#endif
        {
            MEBasePlace place = meUnknownPlace(light);
            if (meProbesFromScreen(meSsgiLight, positionWS, placeNormal, place.probes))
                return place;
        }
    }
#endif
    return meBasePlace(light, positionWS, placeNormal);
}

// The diffuse light from the surroundings of a point (what diffuseColor is multiplied by: irradiance
// / pi). One entry point for every lit material: screen-space GI evaluated for this normal (normal maps
// included) when the map has it and the surface is opaque, else the surface's base light (me_baselight.slang)
// x GTAO. visibility: the GI's ambient occlusion (0..1), or -1 when it is the base light alone (the caller
// then applies AO itself).
float3 meIndirectDiffuseVisibility(MEBaseLight light, float3 positionWS, float3 normalWS, out float visibility)
{
    visibility = -1.0;
    const float3 toEye = meViewDirection(positionWS), placeNormal = mePlaceNormal(meFacetNormal(positionWS, toEye), normalWS, toEye);
#if !(defined(ME_TRANSPARENT) && ME_TRANSPARENT)
    if (meSsgiEnabled())
    {
        float4 sh;
        float3 cocgVis;
        bool complete = meBaseComplete(light);
        float3 surface;
        bool found = meSsgiSample(positionWS, normalWS, complete, sh, cocgVis, surface);
        visibility = saturate(cocgVis.z);
        float3 indirect = meSsgiIrradiance(sh, cocgVis.xy, normalWS, surface) * meFrame.ssgi.y;
        if (complete || !found)  // (complete: the map holds only what moving objects add)
            indirect += meBaseIrradiance(meSeenPlace(light, positionWS, placeNormal), normalWS) * visibility;
#if ME_LEAF_LIGHT
        const MELeafLight leaf = meLeafLight(meBasePlace(light, positionWS, placeNormal), positionWS, normalWS);
        indirect = lerp(indirect, leaf.diffuse, leaf.known);
        visibility = lerp(visibility, leaf.visibility, leaf.known);
#endif
        return indirect;
    }
#endif
    MEBasePlace place = meSeenPlace(light, positionWS, placeNormal);
    meAddGiVolume(place, positionWS);
    return meBaseIrradiance(place, normalWS);
}
float3 meIndirectDiffuseVisibility(float3 positionWS, float3 normalWS, out float visibility)
{
    return meIndirectDiffuseVisibility(meNoBaseLight(), positionWS, normalWS, visibility);
}

#if !(defined(ME_TRANSPARENT) && ME_TRANSPARENT) && !ME_BACKEND_WEBGPU
// GTAO (shaders/screenfx.slang, half resolution) at a point of an opaque surface: the 4 texels around it, those of another
// depth left out (no dark or bright rim around what stands in front of something else).
float meAmbientOcclusion(float3 positionWS)
{
    float4 clip = meWorldToClip(positionWS);
    float2 uv = clip.xy / max(clip.w, 1e-6) * 0.5 + 0.5;
    uint w, h;
    meAmbientOcclusionMap.GetDimensions(w, h);
    int2 texel;
    float4 bilinear;
    meScreenBilinear(uv, float2(w, h), texel, bilinear);
    float sum = 0.0, weights = 0.0;
    for (int i = 0; i < 4; ++i)
    {
        float2 ao = meAmbientOcclusionMap.Load(int3(clamp(texel + ME_SCREEN_TAP[i], int2(0, 0), int2(w, h) - 1), 0)).xy;
        float weight = (bilinear[i] + 1e-3) * exp(-min(abs(ao.y - clip.w) / max(clip.w, 1e-3) * 40.0, 12.0));
        sum += ao.x * weight;
        weights += weight;
    }
    return sum / weights;
}

// How much diffuse light a point that is this open gets when the light between the walls of its corner counts too: a white
// corner stays much brighter than a dark one (Jimenez et al. 2016, a fit to path traced pictures).
float3 meAmbientOcclusionBounced(float open, float3 albedo)
{
    float3 a = 2.0404 * albedo - 0.3324, b = -4.7951 * albedo + 0.6417, c = 2.7552 * albedo + 0.6903;
    return max(float3(open, open, open), ((open * a + b) * open + c) * open);
}
#endif

float3 meIndirectDiffuse(MEBaseLight base, float3 positionWS, float3 normalWS)
{
    float visibility;
    float3 light = meIndirectDiffuseVisibility(base, positionWS, normalWS, visibility);
#if !(defined(ME_TRANSPARENT) && ME_TRANSPARENT) && !ME_BACKEND_WEBGPU
    if (meFrame.ao.x > 0.5)
        light *= meAmbientOcclusion(positionWS);
#endif
    return light;
}
float3 meIndirectDiffuse(float3 positionWS, float3 normalWS) { return meIndirectDiffuse(meNoBaseLight(), positionWS, normalWS); }

// The screen-space reflection of a point (uv on screen) for a roughness (GGX alpha): the 4 texels of the SSR image
// around it (half resolution: where their rays hit in last frame's image, the cone's footprint there, confidence),
// each read from last frame's color at the mip of its cone (half-angle tan ~ alpha) and weighted by its
// confidence. rgb = reflected light (this frame's pre-exposure), a = confidence (bilinear).
// A texel with a negative confidence holds the color itself, what a ray found off the screen (RendererExtension::
// recordTracedReflections): a mirror's picture, so it fades out where a surface is too rough for one. One of -2 to -3 holds the light
// of the surface's own roughness (reflections.slang; the confidence is what is below -2): the G-buffer knew it. Where nobody knew it
// there was one ray for the whole cone, which says little about a rough surface: it fades out there too.
float4 meReflectionsResolve(float2 uv, float roughness)
{
    uint w, h;
    meReflectionsMap.GetDimensions(w, h);
    int2 size = int2(int(w), int(h));
    int2 texel;
    float4 bilinear;
    meScreenBilinear(uv, float2(size), texel, bilinear);
    float coneTan = max(roughness, 0.0);
    float3 sum = 0;
    float confidence = 0.0;
    const float narrow = 1.0 - saturate((roughness - 0.25) / 0.25);
#if !ME_TIER_COMPAT
    const float sharp = 1.0 - saturate((roughness - 0.1) / 0.15);
#endif
    for (int i = 0; i < 4; ++i)
    {
        float4 hit = meReflectionsMap.Load(int3(clamp(texel + ME_SCREEN_TAP[i], int2(0, 0), size - 1), 0));
        if (hit.w < -1.5)
        {
            float w = bilinear[i] * saturate(-hit.w - 2.0);
            sum += hit.rgb * w;
            confidence += w;
            continue;
        }
#if !ME_TIER_COMPAT  // (rays need the Full tier)
        if (hit.w < 0.0)
        {
            float w = bilinear[i] * saturate(-hit.w) * sharp;
            sum += hit.rgb * w;
            confidence += w;
            continue;
        }
#endif
        float wgt = bilinear[i] * saturate(hit.w) * narrow;
        if (wgt <= 0.0)
            continue;
        float mip = clamp(log2(max(hit.z * coneTan, 1.0)), 0.0, meFrame.ssr.w);
        sum += meReflectionHistory.SampleLevel(meSkySampler, hit.xy, mip).rgb * (wgt * meFrame.ssr.z);
        confidence += wgt;
    }
    float3 color = confidence > 1e-5 ? sum / confidence : float3(0, 0, 0);
    return float4(min(color, 60000.0), confidence);
}

// How much of the surroundings a bump of the normal map reflects toward the viewer: nothing where the reflection direction
// goes into the surface. Seen from the front, a thread that faces sideways would else show what is behind the cloth, at a
// grazing angle, where every surface is a mirror: single pixels as bright as the sky. The small margin keeps the triangles
// of smooth, curved shapes out of it. (No facet: everything.)
float meReflectionHorizon(float3 facet, float3 r)
{
    float open = saturate(1.0 + 1.5 * min(dot(facet, r) + 0.15, 0.0));
    return open * open;
}

// How much of the surroundings' reflection reaches the eye from a partly occluded point (Lagarde 2014).
float meSpecularOcclusion(float NdotV, float visibility, float perceptualRoughness)
{
    float roughness = perceptualRoughness * perceptualRoughness;
    return saturate(pow(NdotV + visibility, exp2(-16.0 * roughness - 1.0)) - 1.0 + visibility);
}

#if !(defined(ME_TRANSPARENT) && ME_TRANSPARENT)
// The surroundings a surface with the normal n reflects along r, with screen-space GI (sh, cocg, visibility: its sample):
// its light in the reflection direction where the surroundings are closed (a room reflects the room, not the sky), the
// sky's cubemap (sharp, specular-occluded) where they are open. A complete base light (a lightmap) knows the surroundings and
// their brightness itself: the GI then holds only what moving objects change.
float3 meSsgiEnvironment(MEBasePlace place, bool complete, float3 positionWS, float3 n, float NdotV, float3 r, float perceptual, float4 sh, float2 cocg, float visibility)
{
    float3 surroundings = meSsgiReflection(sh, cocg, r, perceptual * perceptual) * meFrame.ssgi.y;
    float open = meSpecularOcclusion(NdotV, visibility, perceptual);
    if (complete)
        return surroundings * (1.0 - visibility) + meBaseReflection(place, positionWS, n, r, perceptual) * open;
    // reflection probes in front of both, not brighter than the light the GI found around here. Only darker: in directions
    // that are not on screen the GI guesses the sky, which would make a room's reflections glow
    const float found = meLuminance(meSsgiIrradiance(sh, cocg, r)) * meFrame.ssgi.y;
    float4 probes = meReflectionProbes(positionWS, n, r, perceptual, found, 1.0);
    float3 environment = probes.rgb;
    if (probes.a < 0.996)
    {
        // the sky too, on rough surfaces: under a roof that is not on screen nothing else says that it is covered, and the threads
        // of a cloth in the shade shone one by one. (0.7: what the GI takes of the sky where it can only guess, ssgi.slang)
        const float seen = saturate(found / max(0.7 * meLuminance(meAmbient(r)), 1e-6));
        open = min(open, lerp(1.0, seen, saturate(2.0 * perceptual)));
        environment += (surroundings * (1.0 - visibility) + meBaseSkyReflection(place, r, perceptual) * open) * (1.0 - probes.a);
    }
    return environment;
}

// The screen-space reflection (if any) over what the surroundings reflect: from the min smoothness on (faded in over
// 0.15), blurred for the roughness.
float3 meOverSsr(float3 environment, float2 uv, float smoothness, float roughness)
{
    float fade = saturate((smoothness - meFrame.ssr.y) / 0.15);
    if (fade <= 0.0)
        return environment;
    float4 ssr = meReflectionsResolve(uv, roughness);
    return lerp(environment, ssr.rgb, ssr.a * fade);
}
#endif

float3 meShadeLit(MESurface s, float3 positionWS, float3 viewDirWS)
{
    MEBrdf b = meBrdf(s, viewDirWS);
    const float3 facet = meFacetNormal(positionWS, b.v);  // (derivatives: before any branch)

    float4 mask = meBaseShadowMask(s.light);
#if defined(ME_RELIEF) && ME_RELIEF
    const float reliefSun = s.reliefSun;
#else
    const float reliefSun = 1.0;
#endif
#if ME_SURFACE_TYPE
    float3 direct = meTypeMainLight(b, positionWS, mask, reliefSun);
#else
    // main light (shadow looked up only where the surface faces it)
    float3 l = meMainLightDirection();
    float3 sun = meMainLightColor();
    if (meMainLightBaked())
        sun = 0;
    else if (dot(b.n, l) > 0 && any(sun > 0))
    {
#if defined(ME_TRANSPARENT) && ME_TRANSPARENT
        float shadow = meMainLightShadow(positionWS, b.n, lerp(1.0, meMaskChannel(mask, meFrame.sunColor.w), meFrame.shadowMain.y));
#else
        float shadow = meScreenShadow(positionWS);  // the whole shadow (traced), or contact shadows: what the cascades are too coarse for
#if !ME_TIER_COMPAT  // (rays need the Full tier)
        if (meFrame.screenShadows.x < 1.5)
#endif
            shadow = min(shadow, meMainLightShadow(positionWS, b.n, lerp(1.0, meMaskChannel(mask, meFrame.sunColor.w), meFrame.shadowMain.y)));
#endif
        sun *= min(shadow, reliefSun) * meCloudShadow(positionWS) * meMainLightPattern(positionWS);
    }
    float3 direct = meDirect(b, l, l, b.a, 1.0, sun);
#endif
    // point / spot / area lights of this pixel's cluster
    direct += meAdditionalLights(b, positionWS, mask);

    // ambient: diffuse from the normal, specular from the reflection direction
    float3 r = reflect(-b.v, b.n);
    float3 environment;
#if ME_SURFACE_TYPE == ME_SURFACE_COAT
    float3 coatR = reflect(-b.v, s.type.geometricNormal);  // (the lacquer is smooth where the surface under it is not)
    float3 coatEnvironment = 0;
#endif
    float occlusion = saturate(s.occlusion);
    const float3 placeNormal = mePlaceNormal(facet, b.n, b.v);
    MEBasePlace place = meSeenPlace(s.light, positionWS, placeNormal);
    meAddGiVolume(place, positionWS);
    float3 indirect;
    float visibility = -1.0;  // the screen-space GI's (-1: none, GTAO and the base light)
#if !(defined(ME_TRANSPARENT) && ME_TRANSPARENT)
    if (meSsgiEnabled())
    {
        // screen-space GI: diffuse light for the normal, and the surroundings' reflection. The visibility is in the
        // harmonics already (no AO on top)
        float4 sh;
        float3 cocgVis;
        const bool complete = meBaseComplete(s.light);
        float3 surface;
        bool found = meSsgiSample(positionWS, b.n, complete, sh, cocgVis, surface);
        visibility = saturate(cocgVis.z);
        indirect = meSsgiIrradiance(sh, cocgVis.xy, b.n, surface) * meFrame.ssgi.y;
        // (over a complete base light the map holds only what moving objects add; the light itself is this sharp)
        if (complete || !found)
            indirect += meBaseIrradiance(place, b.n) * visibility;
#if ME_LEAF_LIGHT
        const MELeafLight leaf = meLeafLight(place, positionWS, b.n);
        indirect = lerp(indirect, leaf.diffuse, leaf.known);
        sh = lerp(sh, leaf.sh, leaf.known);
        cocgVis = lerp(cocgVis, float3(leaf.cocg, leaf.visibility), leaf.known);
        visibility = saturate(cocgVis.z);
#endif
        environment = meSsgiEnvironment(place, complete, positionWS, b.n, b.NdotV, r, b.perceptual, sh, cocgVis.xy, visibility);
#if ME_SURFACE_TYPE == ME_SURFACE_COAT
        coatEnvironment = meSsgiEnvironment(place, complete, positionWS, s.type.geometricNormal, b.type.coatNdotV, coatR, b.type.coatPerceptual, sh, cocgVis.xy, visibility);
#endif
        if (meFrame.ao.x < 0.5)
            direct *= lerp(1.0, visibility, meFrame.ao.y);
    }
    else
#endif
    {
        indirect = meBaseIrradiance(place, b.n);
        environment = meBaseReflection(place, positionWS, b.n, r, b.perceptual);
#if ME_SURFACE_TYPE == ME_SURFACE_COAT
        coatEnvironment = meBaseReflection(place, positionWS, s.type.geometricNormal, coatR, b.type.coatPerceptual);
#endif
    }
    environment *= meReflectionHorizon(facet, r);  // (a lacquer has no bumps)
#if !(defined(ME_TRANSPARENT) && ME_TRANSPARENT) && !ME_BACKEND_WEBGPU
    // screen-space effects of opaque surfaces (from the depth + normals prepass; off on the Compat tier: SceneRenderer::tierLimits)
    if (meFrame.ao.x > 0.5 || meFrame.ssr.x > 0.5)
    {
        float4 clip = meWorldToClip(positionWS);
        float2 uv = clip.xy / max(clip.w, 1e-6) * 0.5 + 0.5;
        if (meFrame.ao.x > 0.5)
        {
            // (also beside a surface cache and live light, which find the light of the room but not what a crease takes of it)
            float ao = meAmbientOcclusion(positionWS);
            indirect *= meAmbientOcclusionBounced(ao, b.diffuseColor);
            environment *= meSpecularOcclusion(b.NdotV, ao, b.perceptual);
#if ME_SURFACE_TYPE == ME_SURFACE_COAT
            coatEnvironment *= meSpecularOcclusion(b.type.coatNdotV, ao, b.type.coatPerceptual);
#endif
            direct *= lerp(1.0, ao, meFrame.ao.y);
        }
        if (meFrame.ssr.x > 0.5)
        {
            environment = meOverSsr(environment, uv, s.smoothness, b.a);
#if ME_SURFACE_TYPE == ME_SURFACE_COAT
            coatEnvironment = meOverSsr(coatEnvironment, uv, s.type.coatSmoothness, b.type.coatA);
#endif
        }
    }
#endif
#if ME_SURFACE_TYPE
#if ME_SURFACE_TYPE != ME_SURFACE_COAT
    float3 coatEnvironment = 0;
#endif
    float3 ambient = meTypeAmbient(b, s.light, positionWS, placeNormal, indirect, meLightBehind(positionWS, placeNormal, b.n), environment, coatEnvironment, visibility < 0.0 ? 1.0 : visibility) * occlusion;
#else
    float3 ambientSpecular = meEnvBRDF(b.f0, b.perceptual, b.NdotV) * environment;
    float3 ambient = (b.diffuseColor * indirect + ambientSpecular) * occlusion;
#endif

    return direct + ambient + s.emission;
}

// Single-value forms of meAdditionalLightsDiffuse (shader graph engine inputs).
float3 meAdditionalLightsLit(float3 positionWS, float3 normalWS)
{
    float3 lit, radiance;
    meAdditionalLightsDiffuse(positionWS, normalWS, lit, radiance);
    return lit;
}
float3 meAdditionalLightsRadiance(float3 positionWS, float3 normalWS)
{
    float3 lit, radiance;
    meAdditionalLightsDiffuse(positionWS, normalWS, lit, radiance);
    return radiance;
}
