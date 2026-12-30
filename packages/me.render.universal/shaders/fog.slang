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

// The most light a point or spot light can bring into the cell (fogLight): `average` = of 1 / distance^2 over its piece of the view ray.
// Everything that differs from one place of the cell to another (cone, phase, range) counts where it is the brightest.
float fogMostLight(MELight light, FogPlace place, float width, float average)
{
    const float3 middle = place.origin + place.direction * (0.5 * (place.along.x + place.along.y));
    const float3 from = middle - light.positionRange.xyz;
    const float distance = length(from);
    const float size = 0.5 * (place.along.y - place.along.x) + width;    // (no place of the cell is farther from its middle)
    const float turn = distance > size ? size / (distance - size) : 2.0; // how much a cosine changes over the cell at most
    const float3 direction = from / max(distance, 1e-4);
    float light1 = average * meRangeWindow(pow(max(distance - size, 0.0), 2.0), light.positionRange.w);
    if (uint(light.colorType.w) == ME_LIGHT_SPOT)
    {
        const float cosAngle = min(dot(direction, light.directionCos.xyz) + turn, 1.0);
        const float s = saturate((cosAngle - light.directionCos.w) / max(light.params.x - light.directionCos.w, 1e-4));
        light1 *= s * s;
    }
    const float g = fog.scatter.w, cosPhase = -dot(place.direction, direction);
    return light1 * fogPhase(clamp(cosPhase + (g >= 0.0 ? turn : -turn), -1.0, 1.0), g);
}
FogLightPlace fogLightPlace(MELight light, FogPlace place, float width, out float most)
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
    const float average = (last - first) / (beside * length);
    most = fogMostLight(light, place, width, average);
    o.share = average * max(beside2 + (along - middle) * (along - middle), 1e-4);  // (as meSampleLight's nearest)
    return o;
}

// What an unshadowed point or spot light brings into a cell, the same in every frame: an average along the middle of the cell. Only good to
// compare a light that has changed with what it was in the last frame.
float fogMeanLight(float3 position, float range, float3 forward, float cosOuter, float cosInner, bool spot, FogPlace cell, float width)
{
    const float3 to = position - cell.origin;
    const float middle = dot(to, cell.direction);
    const float beside2 = max(dot(to, to) - middle * middle, 0.0);
    const float beside = sqrt(beside2 + max(0.25 * width * width, 1e-4));
    const float first = atan((cell.along.x - middle) / beside), last = atan((cell.along.y - middle) / beside);
    const float along = middle + beside * tan(0.5 * (first + last));
    const float3 from = cell.origin + cell.direction * along - position;
    const float distance2 = max(dot(from, from), 1e-6);
    const float3 direction = from * rsqrt(distance2);
    float light = (last - first) / (beside * max(cell.along.y - cell.along.x, 1e-4)) * meRangeWindow(distance2, range);
    if (spot)
    {
        const float s = saturate((dot(direction, forward) - cosOuter) / max(cosInner - cosOuter, 1e-4));
        light *= s * s;
    }
    return light * fogPhase(-dot(cell.direction, direction), fog.scatter.w);
}

// Where a place that moves with a light was in the last frame.
float3 fogWithLight(float3 p, MELight light, FogVolume was)
{
    float3 d = p - light.positionRange.xyz;
    const float3 a = light.directionCos.xyz, b = was.worldToLocal[2].xyz;
    const float3 axis = cross(a, b);
    const float c = dot(a, b);
    if (uint(light.colorType.w) == ME_LIGHT_SPOT && c > 0.0)  // (turned the shortest way; a jump further than that is no movement)
        d = d * c + cross(axis, d) + axis * (dot(axis, d) / (1.0 + c));
    return was.worldToLocal[0].xyz + d;
}

// What the lights that have changed since the last frame mean for a cell.
struct FogChange
{
    float3 light;    // how many times as much light there is now, all lights together
    float3 with;     // where the light of the moving lights was in the last frame: the place that keeps its distance to them
    float3 there;    // and how many times as much light there is now as was there
    float moving;    // what they bring here at most (0: none has moved)
    float all;       // and that with the light here of all that stands still
};

// Light scattered by a unit of fog at a place towards the camera, per unit of
// scattering coefficient: sun + ambient + local lights (pre-exposed). The ambient light is that of `front`, where the ray enters
// the cell: without a depth buffer the place, somewhere in the cell, can be behind the wall the cell ends at, and the sky out there must
// not light the room.
// `most`: what it would be at most, with nothing in the way of any light. More cannot be left from the last frames either (csInject).
// `middle`: the whole cell along the middle of its column, for `change`.
float3 fogLight(FogPlace place, FogPlace middle, float width, out float3 most, out FogChange change)
{
    const float3 p = place.position, d = place.direction;
    float g = fog.scatter.w;
    // shader light values are illuminance / pi
    const float3 sun = (meMainLightInBase() ? float3(0, 0, 0) : meMainLightColor()) * ME_FOG_PI * fogPhase(dot(d, meMainLightDirection()), g) * fog.mult.x;
    const float3 air = meAirLight(place.front).average * fog.mult.z;
    const float3 l = sun * (place.sun * meCloudShadow(p) * meMainLightPattern(p)) + air;
    MEBrdf b;
    b.n = float3(0, 1, 0);
    b.v = b.n;
    b.NdotV = 1;
    b.diffuseColor = 1;
    b.f0 = 0;
    b.perceptual = 1;
    b.a = 1;
    float3 local = 0, mostLocal = 0, now = 0, before = 0, still = 0;  // (of the lights that have changed: now, before, and minus their part of `local`)
    float3 beside = 0;                                               // (and now, as strong as they were before)
    const float3 center = middle.origin + middle.direction * (0.5 * (middle.along.x + middle.along.y));
    float4 with = 0;  // weighted by what each brings; w = the weights
    float3 mostMoving = 0;
    uint globals = meGlobalLightCount();
    for (uint i = 0; i < globals; ++i)
    {
        if (meLights[i].params.w < -0.5)
            continue;  // in the probes' light
        MELightSample s = meSampleLight(b, meLights[i], p);
        const float strength = meLightInFog(meLights[i]) * fogPhase(dot(d, s.l), g);
        local += s.radiance * strength;
        mostLocal += meLights[i].colorType.rgb * strength;
    }
    if (meLightCount() > globals)
    {
        uint2 cluster = meClusters[meClusterIndex(p)];
        for (uint i = 0; i < cluster.y; ++i)
        {
            const uint index = meLightIndices[cluster.x + i];
            MELight light = meLights[index];
            if (!meIsLight(light) || light.params.w < -0.5)
                continue;
            light.colorType.rgb *= meLightInFog(light);
            const uint type = uint(light.colorType.w);
            FogLightPlace at = { p, 1.0 };
            float reach = 0.0;
            if (type == ME_LIGHT_POINT || type == ME_LIGHT_SPOT)
            {
                at = fogLightPlace(light, place, width, reach);
                mostLocal += light.colorType.rgb * reach;
            }
            else
            {
                // (an area light is bright next to it only as a surface is, and its phase and side hardly matter there)
                const float3 from = p - light.positionRange.xyz;
                const float size = place.along.y - place.along.x + width + max(light.params.x, light.params.y);
                const float near = max(length(from) - size, 0.0);
                if (light.params.z > 0.5 || dot(from, light.directionCos.xyz) > -size)
                    mostLocal += light.colorType.rgb * (meRangeWindow(near * near, light.positionRange.w) / (near * near + 1.0) * fogPhase(near > 0.0 ? dot(d, -from) / length(from) : sign(g), g));
            }
            const FogVolume was = fogVolumes[fog.jitter.z > 0.5 ? uint(fog.noise.w) + index : 0u];
            const bool changed = fog.jitter.z > 0.5 && was.worldToLocal[0].w > 0.5 && (type == ME_LIGHT_POINT || type == ME_LIGHT_SPOT);
            MELightSample s = meSampleLight(b, light, at.position);
            const bool lit = any(s.radiance > 0);
            if (!lit && !changed)
                continue;
            const float shadow = fogLightShadow(light, at.position);
            if (lit)
                local += s.radiance * (at.share * fogPhase(dot(d, s.l), g) * shadow);
            if (changed)
            {
                const bool spot = type == ME_LIGHT_SPOT;
                const float range = light.positionRange.w;
                const float brings = shadow * fogMeanLight(light.positionRange.xyz, range, light.directionCos.xyz, light.directionCos.w, light.params.x, spot, middle, width);
                now += light.colorType.rgb * brings;
                beside += was.worldToLocal[1].rgb * brings;
                // (A lamp that was only switched on, off or dimmed has not moved, and one that was not there has no place of its own in the
                // last frame. Their light is in what changes at the same place of the world.)
                if (was.worldToLocal[1].w > 0.5)
                {
                    const float3 most1 = light.colorType.rgb * reach;  // (also when it only shines into a corner of the cell)
                    const float weight = max(most1.r, max(most1.g, most1.b));
                    mostMoving += most1;
                    with += float4(fogWithLight(center, light, was), 1.0) * weight;
                }
                before += was.worldToLocal[1].rgb * (shadow * fogMeanLight(was.worldToLocal[0].xyz, range, was.worldToLocal[2].xyz, was.worldToLocal[2].w, light.params.x, spot, middle, width));
                still -= lit ? s.radiance * (at.share * fogPhase(dot(d, s.l), g) * shadow) : float3(0, 0, 0);
            }
        }
    }
    // (the light that has not changed is in both)
    const float3 rest = l + max(local + still, 0.0) * ME_FOG_PI * fog.mult.y;
    const float3 scale = ME_FOG_PI * fog.mult.y;
    change.light = 1;
    change.with = center;
    change.there = 1;
    change.moving = change.all = 0;
    if (any(now != before))
        change.light = (rest + now * scale + 1e-9) / (rest + before * scale + 1e-9);
    if (with.w > 0.0)
    {
        change.with = with.xyz / with.w;
        change.there = (rest + now * scale + 1e-9) / (rest + beside * scale + 1e-9);
        change.moving = meLuminance(mostMoving * scale);
        change.all = meLuminance(rest + mostMoving * scale);
    }
    // (more by what differs between the places of a cell in one frame and the next)
    most = sun * 1.1 + air * 1.5 + mostLocal * (2.0 * ME_FOG_PI * fog.mult.y);
    return l + local * ME_FOG_PI * fog.mult.y;
}

// How far the last frame's light is worth anything where there is `times` as much now: less the more it has changed.
float fogKept(float3 times)
{
    return saturate(1.5 * min(min(times.r, min(times.g, times.b)), 1.0 / max(max(times.r, max(times.g, times.b)), 1e-6)));
}

// The last frame's froxels at a place (false: it was not in them).
bool fogHistory(float3 p, out float4 h)
{
    h = 0;
    const float4x4 prev = meColumns(fog.prevViewProj[0], fog.prevViewProj[1], fog.prevViewProj[2], fog.prevViewProj[3]);
    const float4 clip = mul(prev, float4(p, 1.0));
    if (clip.w <= 1e-5)
        return false;
    const float2 uv = (clip.xy / clip.w * 0.5 + 0.5) * meFrame.fog3.xy;
    const float3 origin = fog.prevCamera.w > 0.5 ? p - fog.prevForward.xyz * dot(p - fog.prevCamera.xyz, fog.prevForward.xyz) : fog.prevCamera.xyz;
    const float w = meFogSliceOf(length(p - origin)) / fog.grid.z;
    if (any(uv < 0.0) || any(uv > 1.0) || w > 1.0)
        return false;
    h = inVolume.SampleLevel(float3(uv, w), 0);
    h.rgb *= fog.wind.w;
    return true;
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
    float3 most = 0;  // the light a unit of fog can scatter here
    FogChange change = (FogChange)0;
    if (extinction > 0.0)
    {
        float3 besideOrigin;
        const float3 beside = fogRay(float2(id.xy) + float2(1.5, 0.5), besideOrigin);
        FogPlace cell = place;
        cell.origin = origin;
        cell.direction = direction;
        cell.along = float2(meFogDistanceOf(float(id.z)), meFogDistanceOf(float(id.z) + 1.0));
        result.rgb = scattering * fogLight(place, cell, length(besideOrigin + beside * middleDistance - middle), most, change);
        most *= scattering / extinction;
    }

    // Last frame's value, when it is there: at the same place in the world (the middle of the cell) for what stands still, at the same place
    // beside the lights for the light of those that move. The driver's seat is where the headlights shone a moment ago: remembered in the
    // world alone, their light would come into the car. And air never holds more light than the lights can bring there now: a light that is
    // gone, or what the grid's blending carried along.
    if (fog.mult.w > 0.0)
    {
        float4 h, moved;
        float weight = fogHistory(middle, h) ? 1.0 : 0.0;
        if (extinction > 0.0)
        {
            h.rgb *= change.light;  // (little is left of it where there was almost none)
            weight *= fogKept(change.light);
            if (change.moving > 0.0)
            {
                // How much of the light is theirs, at most. What there is beyond that where they were is the light of others, and that has not
                // come along: a torch turns with the camera, but the beam in the window it passed stays where it is.
                const bool seen = fogHistory(change.with, moved);
                moved.rgb *= change.there;
                const float held = meLuminance(moved.rgb * extinction / max(scattering * moved.a, 1e-12));
                const float share = change.moving / max(max(change.all, held), 1e-9);
                const float known = seen ? share * fogKept(change.there) : 0.0;
                const float sum = weight * (1.0 - share) + known;
                h = (h * (weight * (1.0 - share)) + moved * known) / max(sum, 1e-6);
                weight = sum;
            }
            h.rgb = min(h.rgb, most * h.a);
        }
        result = lerp(result, h, fog.mult.w * weight);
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
