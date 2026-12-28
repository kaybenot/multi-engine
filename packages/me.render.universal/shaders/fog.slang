// Volumetric fog (src/Fog.cpp): every froxel of the grid gets the fog's density (height fog,
// noise, local fog volumes) and the light it scatters towards the camera (sun with its shadow
// map, ambient light, clustered lights), blended with last frame's (reprojected); then every
// column is integrated from the camera. Set 0 is the scene's frame set, set 1 the fog's.
#define ME_OBJECT_LIGHT 0  // (me_baselight.slang: the air has no light record)
#define ME_AIR_LIGHT 1     // (me_lighting.slang: it takes the light of the place it is in)
#include "me_tier.slang"
#include "me_depth.slang"
#include "me_fog.slang"
#include "me_fog_params.slang"

[[vk::binding(1, 1)]] [[vk::image_format("rgba16f")]] ME_WRITE_TEXTURE(Texture3D)<float4> outVolume;
[[vk::binding(2, 1)]] Sampler3D inVolume;  // inject: history; integrate: this frame's froxels
[[vk::binding(3, 1)]] StructuredBuffer<FogVolume> fogVolumes;
[[vk::binding(4, 1)]] Sampler2D sceneDepth;  // inject: what the opaque objects left (fog.prevForward.w = 1: there is one)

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

// A place of the grid's columns and rows on the screen (normalized device coordinates).
float2 fogNdc(float2 cell) { return cell / fog.grid.xy / meFrame.fog3.xy * 2.0 - 1.0; }

// The view ray there: its origin and direction.
float3 fogRay(float2 cell, out float3 origin)
{
    float2 ndc = fogNdc(cell);
    float4 far = mul(meInvViewProjMatrix(), float4(ndc, ME_DEPTH_FAR, 1.0));
    float4 near = mul(meInvViewProjMatrix(), float4(ndc, ME_DEPTH_NEAR, 1.0));
    float3 farP = far.xyz / far.w, nearP = near.xyz / near.w;
    origin = meFogRayOrigin(nearP);
    return normalize(farP - nearP);
}

// How far the camera sees there: the distance to the opaque surface.
float fogSeen(float2 cell, float3 origin)
{
    const float2 ndc = fogNdc(cell);
    if (fog.prevForward.w < 0.5 || any(abs(ndc) >= 1.0))
        return 1e9;
    const float depth = ME_LOAD(sceneDepth, int3(int2((ndc * 0.5 + 0.5) * meFrame.screen.xy), 0)).r;
    if (meDepthIsFar(depth))
        return 1e9;
    const float4 surface = mul(meInvViewProjMatrix(), float4(ndc, depth, 1.0));
    return length(surface.xyz / surface.w - origin);
}

// Where the light of a cell is taken from.
struct FogPlace
{
    float3 position;
    float3 front;      // where its view ray enters the cell
    float3 origin;     // of the view ray
    float3 direction;
    float2 along;      // the piece of the ray in the cell (distances)
    float sun;         // how much of the sun gets into the cell past its shadow map (0..1)
};

// The place of a hidden cell: no part of it is in front of what the camera sees there. It is not seen itself, but the cells of the grid
// are blended, and the camera may move and see it: it must not hold the light of another place.
FogPlace fogHiddenPlace(uint2 cell, float slice, float2 at, float seen)
{
    const float start = meFogDistanceOf(slice), end = meFogDistanceOf(slice + 1.0);
    FogPlace place;
    float2 column = float2(cell) + at;
    place.along = float2(start, end);
    // Next to it the camera may see as far (the edge of a post, a wall running away from it): the air there is what it is blended with.
    float farthest = start;
    for (uint i = 0u; i < 4u; ++i)
    {
        const float2 beside = float2(cell) + 0.5 + float2((i & 1u) != 0u ? 1.0 : -1.0, (i & 2u) != 0u ? 1.0 : -1.0);
        float3 origin;
        const float3 direction = fogRay(beside, origin);
        const float there = fogSeen(beside, origin) * 0.998 - 0.01;
        if (there > farthest)
        {
            farthest = there;
            column = beside;
            place.along.y = min(end, there);
        }
    }
    // Just behind a surface: the air in front of it, as the cell before. Farther behind it (a lantern, and the night behind it) the cell is
    // a place of its own: with the light in front of the lantern it would show a streak as soon as the camera moves past.
    const float before = meFogDistanceOf(max(slice - 1.0, 0.0));
    if (farthest <= start && seen > before)
        place.along = float2(before, seen);
    place.direction = fogRay(column, place.origin);
    place.position = place.origin + place.direction * lerp(place.along.x, place.along.y, fog.grid.w + 0.5);
    place.front = place.origin + place.direction * place.along.x;
    place.sun = fogSunShadow(place.position);
    return place;
}

// Four places spread over the cell, others every frame: the sun's shadow at all of them (the edges of its beams would crawl with
// one), everything else at the first. Only places the camera sees: a cell that a wall goes through would else bring the sunlight
// behind the wall into the room.
FogPlace fogPlace(uint2 cell, float slice)
{
    static const float3 spread[4] = { float3(0.0, 0.0, 0.0), float3(0.25, 0.5, 0.5), float3(0.5, 0.25, 0.75), float3(0.75, 0.75, 0.25) };
    const float start = meFogDistanceOf(slice), end = meFogDistanceOf(slice + 1.0);
    FogPlace place = (FogPlace)0;
    float found = 0.0, sun = 0.0, farthest = 0.0;
    float2 deepest = 0.5;
    for (uint i = 0u; i < 4u; ++i)
    {
        const float3 at = frac(float3(fog.jitter.xy, fog.grid.w + 0.5) + spread[i]);
        const float distance = meFogDistanceOf(slice + at.z);
        float3 origin;
        const float3 direction = fogRay(float2(cell) + at.xy, origin);
        const float seen = max(fogSeen(float2(cell) + at.xy, origin) * 0.998 - 0.01, 0.0);
        if (seen > farthest)
        {
            farthest = seen;
            deepest = at.xy;
        }
        if (seen < distance)
            continue;
        const float3 position = origin + direction * distance;
        sun += fogSunShadow(position);
        if (found < 0.5)
        {
            place.position = position;
            place.front = origin + direction * start;
            place.origin = origin;
            place.direction = direction;
            place.along = float2(start, min(end, seen));
        }
        found += 1.0;
    }
    if (found < 0.5)
        return fogHiddenPlace(cell, slice, deepest, farthest);
    place.sun = sun / found;
    return place;
}

// Point and spot lights in the cell. Close to a light its light grows with the square of the nearness: taken at a single place of the cell, a
// cell beside a lantern would be a hundred times brighter in one frame than in the next. So the average along the piece of the view ray is
// worked out, and the place the rest is asked at (cone, pattern, shadow) lies where most of the light comes from (Kulla and Fajardo 2012).
struct FogLightPlace
{
    float3 position;
    float share;  // the average of 1 / distance^2 against that at the position
};
FogLightPlace fogLightPlace(MELight light, FogPlace place, float width)
{
    const float3 to = light.positionRange.xyz - place.origin;
    const float middle = dot(to, place.direction);                           // where the ray is nearest to it
    const float beside2 = max(dot(to, to) - middle * middle, 0.0);
    const float beside = sqrt(beside2 + max(0.25 * width * width, 1e-4));    // (the cell is as wide as it is)
    const float length = max(place.along.y - place.along.x, 1e-4);
    const float first = atan((place.along.x - middle) / beside), last = atan((place.along.x + length - middle) / beside);
    const float along = middle + beside * tan(lerp(first, last, fog.grid.w + 0.5));
    FogLightPlace o;
    o.position = place.origin + place.direction * along;
    o.share = (last - first) / (beside * length) * max(beside2 + (along - middle) * (along - middle), 1e-4);  // (as meSampleLight's nearest)
    return o;
}

// Light scattered by a unit of fog at a place towards the camera, per unit of
// scattering coefficient: sun + ambient + local lights (pre-exposed). The ambient light is that of `front`, where the ray enters
// the cell: without a depth buffer the place, somewhere in the cell, can be behind the wall the cell ends at, and the sky out there must
// not light the room.
float3 fogLight(FogPlace place, float width)
{
    const float3 p = place.position, d = place.direction;
    float g = fog.scatter.w;
    // shader light values are illuminance / pi
    float3 l = (meMainLightInBase() ? float3(0, 0, 0) : meMainLightColor()) * ME_FOG_PI * place.sun * meCloudShadow(p) * meMainLightPattern(p) * fogPhase(dot(d, meMainLightDirection()), g) * fog.mult.x;
    l += meAirLight(place.front).average * fog.mult.z;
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
            const uint type = uint(light.colorType.w);
            FogLightPlace at = { p, 1.0 };
            if (type == ME_LIGHT_POINT || type == ME_LIGHT_SPOT)
                at = fogLightPlace(light, place, width);
            MELightSample s = meSampleLight(b, light, at.position);
            if (any(s.radiance > 0))
                local += s.radiance * (at.share * fogPhase(dot(d, s.l), g) * fogLightShadow(light, at.position));
        }
    }
    return l + local * ME_FOG_PI * fog.mult.y;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csInject(uint3 id : SV_DispatchThreadID)
{
    if (any(id >= uint3(fog.grid.xyz)))
        return;
    const FogPlace place = fogPlace(id.xy, float(id.z));
    float3 p = place.position;
    float3 origin;
    const float3 direction = fogRay(float2(id.xy) + 0.5, origin);
    const float middleDistance = meFogDistanceOf(float(id.z) + 0.5);
    const float3 middle = origin + direction * middleDistance;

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
    {
        float3 besideOrigin;
        const float3 beside = fogRay(float2(id.xy) + float2(1.5, 0.5), besideOrigin);
        result.rgb = scattering * fogLight(place, length(besideOrigin + beside * middleDistance - middle));
    }

    // last frame's value at the middle of the cell (reprojected), when it is there
    if (fog.mult.w > 0.0)
    {
        p = middle;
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
