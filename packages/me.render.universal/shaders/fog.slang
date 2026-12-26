// Volumetric fog (src/Fog.cpp): every froxel of the grid gets the fog's density (height fog,
// noise, local fog volumes) and the light it scatters towards the camera (sun with its shadow
// map, ambient light, clustered lights), blended with last frame's (reprojected); then every
// column is integrated from the camera. Set 0 is the scene's frame set, set 1 the fog's.
#define ME_OBJECT_LIGHT 0  // (me_baselight.slang: the air has no light record)
#include "me_tier.slang"
#include "me_depth.slang"
#include "me_fog.slang"
#include "me_fog_params.slang"

[[vk::binding(1, 1)]] [[vk::image_format("rgba16f")]] ME_WRITE_TEXTURE(Texture3D)<float4> outVolume;
[[vk::binding(2, 1)]] Sampler3D inVolume;  // inject: history; integrate: this frame's froxels
[[vk::binding(3, 1)]] StructuredBuffer<FogVolume> fogVolumes;

float fogHash(float3 p)
{
    p = frac(p * 0.3183099 + 0.1);
    p *= 17.0;
    return frac(p.x * p.y * p.z * (p.x + p.y + p.z));
}

float fogValueNoise(float3 x)
{
    float3 i = floor(x);
    float3 f = frac(x);
    f = f * f * (3.0 - 2.0 * f);
    return lerp(lerp(lerp(fogHash(i + float3(0, 0, 0)), fogHash(i + float3(1, 0, 0)), f.x),
                     lerp(fogHash(i + float3(0, 1, 0)), fogHash(i + float3(1, 1, 0)), f.x), f.y),
                lerp(lerp(fogHash(i + float3(0, 0, 1)), fogHash(i + float3(1, 0, 1)), f.x),
                     lerp(fogHash(i + float3(0, 1, 1)), fogHash(i + float3(1, 1, 1)), f.x), f.y), f.z);
}

float fogNoise(float3 p)  // 0..1, two octaves
{
    return fogValueNoise(p) * 0.65 + fogValueNoise(p * 2.7 + 13.1) * 0.35;
}

float fogPhase(float cosTheta, float g)
{
    float g2 = g * g;
    return (1.0 - g2) / (4.0 * ME_FOG_PI * pow(max(1.0 + g2 - 2.0 * g * cosTheta, 1e-4), 1.5));
}

// The sun's shadow at a point of the fog: one tap of the cascade.
float fogSunShadow(float3 p)
{
    uint count = uint(meFrame.shadowMain.x);
    if (count == 0)
        return 1.0;
    float viewDepth = -meWorldToView(p).z;
    if (viewDepth >= meFrame.shadowFade.x)
        return 1.0;
    uint c = meCascadeIndex(p);
    if (c >= count)
        return 1.0;
    float4 clip = mul(meCascadeMatrix(c), float4(p, 1));
    float3 ndc = clip.xyz / clip.w;
    float s = meShadowTap(false, ndc.xy * 0.5 + 0.5, float(c), saturate(ndc.z), float4(0, 0, 1, 1));
    float fade = saturate((meFrame.shadowFade.x - viewDepth) * meFrame.shadowFade.y);
    return lerp(1.0, s, meFrame.shadowMain.y * fade);
}

// A local light's shadow at a point of the fog: one tap of its atlas tile.
float fogLightShadow(MELight light, float3 p)
{
    uint first = uint(light.up.w);
    if (first == 0)
        return 1.0;
    float3 d = p - light.positionRange.xyz;
    uint view = first - 1;
    if (uint(light.colorType.w) != ME_LIGHT_SPOT)
        view += meCubeFace(d);
    MEShadowView v = meShadowViews[view];
    float4 clip = mul(meColumns(v.viewProj[0], v.viewProj[1], v.viewProj[2], v.viewProj[3]), float4(p, 1));
    if (clip.w <= 1e-5)
        return 1.0;
    float3 ndc = clip.xyz / clip.w;
    if (any(abs(ndc.xy) > 1.0))
        return 1.0;
    float2 uv = v.rect.xy + (ndc.xy * 0.5 + 0.5) * v.rect.zw;
    float s = meShadowTap(true, uv, 0, saturate(ndc.z), float4(v.rect.xy, v.rect.xy + v.rect.zw));
    return lerp(1.0, s, light.right.w);
}

// Light scattered by a unit of fog at p towards the camera (looking along d), per unit of
// scattering coefficient: sun + ambient + local lights (pre-exposed). The ambient light is that of `front`, where the ray enters
// the cell: p, somewhere in the cell, can be behind the wall the cell ends at, and the sky out there must not light the room.
float3 fogLight(float3 p, float3 front, float3 d)
{
    float g = fog.scatter.w;
    // shader light values are illuminance / pi
    float3 l = (meMainLightInBase() ? float3(0, 0, 0) : meMainLightColor()) * ME_FOG_PI * fogSunShadow(p) * meCloudShadow(p) * meMainLightPattern(p) * fogPhase(dot(d, meMainLightDirection()), g) * fog.mult.x;
    l += meBaseAverage(front) * fog.mult.z;
    MEBrdf b;
    b.n = float3(0, 1, 0);
    b.v = b.n;
    b.NdotV = 1;
    b.diffuseColor = 1;
    b.f0 = 0;
    b.perceptual = 1;
    b.a = 1;
    float3 local = 0;
    uint globals = meGlobalLightCount();
    for (uint i = 0; i < globals; ++i)
    {
        if (meLights[i].params.w < -0.5)
            continue;  // in the probes' light
        MELightSample s = meSampleLight(b, meLights[i], p);
        local += s.radiance * fogPhase(dot(d, s.l), g);
    }
    if (meLightCount() > globals)
    {
        uint2 cluster = meClusters[meClusterIndex(p)];
        for (uint i = 0; i < cluster.y; ++i)
        {
            MELight light = meLights[meLightIndices[cluster.x + i]];
            if (!meIsLight(light) || light.params.w < -0.5)
                continue;
            MELightSample s = meSampleLight(b, light, p);
            if (any(s.radiance > 0))
                local += s.radiance * fogPhase(dot(d, s.l), g) * fogLightShadow(light, p);
        }
    }
    return l + local * ME_FOG_PI * fog.mult.y;
}

// World position of a point of the grid (x, y in columns / rows, slice in 0..slices).
float3 fogRay(float2 cell, out float3 origin)
{
    float2 screenUv = cell / fog.grid.xy / meFrame.fog3.xy;
    float2 ndc = screenUv * 2.0 - 1.0;
    float4 far = mul(meInvViewProjMatrix(), float4(ndc, ME_DEPTH_FAR, 1.0));
    float4 near = mul(meInvViewProjMatrix(), float4(ndc, ME_DEPTH_NEAR, 1.0));
    float3 farP = far.xyz / far.w, nearP = near.xyz / near.w;
    origin = meFogRayOrigin(nearP);
    return normalize(farP - nearP);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csInject(uint3 id : SV_DispatchThreadID)
{
    if (any(id >= uint3(fog.grid.xyz)))
        return;
    float3 o;
    float3 d = fogRay(float2(id.xy) + 0.5, o);
    float distance = meFogDistanceOf(float(id.z) + 0.5 + fog.grid.w);
    float3 p = o + d * distance;

    // density: height fog (with noise), local volumes
    float extinction = meFogDensity(p.y);
    if (fog.noise.x > 0.0)
        extinction *= saturate(lerp(1.0, fogNoise((meAbsoluteWorld(p) - fog.wind.xyz * fog.noise.z) * fog.noise.y) * 2.0, fog.noise.x));
    float3 scattering = fog.scatter.rgb * extinction;
    uint volumes = uint(fog.noise.w);
    for (uint i = 0; i < volumes; ++i)
    {
        FogVolume v = fogVolumes[i];
        float4 p1 = float4(p, 1.0);
        float3 q = float3(dot(v.worldToLocal[0], p1), dot(v.worldToLocal[1], p1), dot(v.worldToLocal[2], p1));
        float3 inside = v.halfSize.xyz - abs(q);
        if (any(inside < 0.0))
            continue;
        float e = v.albedoExtinction.w * saturate(min(min(inside.x, inside.y), inside.z) / max(v.halfSize.w, 1e-3));
        if (v.noise.x > 0.0)
            e *= saturate(lerp(1.0, fogNoise((meAbsoluteWorld(p) - v.scroll.xyz * fog.noise.z) * v.noise.y) * 2.0, v.noise.x));
        extinction += e;
        scattering += v.albedoExtinction.rgb * e;
    }
    float4 result = float4(0, 0, 0, extinction);
    if (extinction > 0.0)
        result.rgb = scattering * fogLight(p, o + d * meFogDistanceOf(float(id.z)), d);

    // last frame's value at this point (reprojected), when it is there
    if (fog.mult.w > 0.0)
    {
        float4x4 prev = meColumns(fog.prevViewProj[0], fog.prevViewProj[1], fog.prevViewProj[2], fog.prevViewProj[3]);
        float4 clip = mul(prev, float4(p, 1.0));
        if (clip.w > 1e-5)
        {
            float2 uv = (clip.xy / clip.w * 0.5 + 0.5) * meFrame.fog3.xy;
            float3 prevOrigin = fog.prevCamera.w > 0.5 ? p - fog.prevForward.xyz * dot(p - fog.prevCamera.xyz, fog.prevForward.xyz) : fog.prevCamera.xyz;
            float w = meFogSliceOf(length(p - prevOrigin)) / fog.grid.z;
            if (all(uv >= 0.0) && all(uv <= 1.0) && w <= 1.0)
            {
                float4 h = inVolume.SampleLevel(float3(uv, w), 0);
                h.rgb *= fog.wind.w;
                result = lerp(result, h, fog.mult.w);
            }
        }
    }
    outVolume.Store(id, result);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csIntegrate(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= uint2(fog.grid.xy)))
        return;
    uint slices = uint(fog.grid.z);
    float3 sum = 0;
    float transmittance = 1.0;
    float start = 0.0;
    for (uint z = 0; z < slices; ++z)
    {
        float end = meFogDistanceOf(float(z + 1));
        float ds = end - start;
        start = end;
        float4 s = ME_LOAD(inVolume, int4(id.xy, z, 0));
        float e = max(s.a, 1e-7);
        float t = exp(-e * ds);
        sum += transmittance * (s.rgb - s.rgb * t) / e;  // energy-conserving (Hillaire 2015)
        transmittance *= t;
        outVolume.Store(uint3(id.xy, z), float4(sum, transmittance));
    }
}
