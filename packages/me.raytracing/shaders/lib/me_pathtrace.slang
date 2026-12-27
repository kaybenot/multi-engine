// The path tracer (docs/design/ray-tracing.md): the light that arrives at receivers after any number of bounces.
//   Surface   a point with a normal (a lightmap texel): the light its half sphere receives
//   Probe     a point in the air: the light from everywhere
//   Ray       a point and a direction: the light seen that way (a picture, a reflection probe's texel)
// Every dispatch adds samples to a range of receivers; the sums are divided when they are read (TraceResult).
//
// Units are the renderer's (shaders/lib/me_lighting.slang): a lamp of intensity 1 lights a white surface facing it to 1, so
// what surfaces receive is kept divided by pi. Surfaces reflect diffusely.
#pragma once
#include "me_rays.slang"
#include "me_raysampling.slang"

struct RtLight
{
    float4 positionRange;
    float4 colorType;     // w: 0 point, 1 spot, 2 rectangle, 3 disc, 4 directional
    float4 directionCos;
    float4 params;        // spot: x cos(inner); area: x half width, y half height; z: size, w: 1 two-sided + 2 direct + 4 x (channel + 1)
    float4 right;
    float4 up;
};
struct RtReceiver
{
    float3 position;
    uint kind;        // 0 surface, 1 probe, 2 ray
    float3 direction;
    uint seed;
};
struct RtResult  // sums over the samples
{
    float4 light;     // rgb: radiance; w: samples
    float4 alongX;    // rgb: radiance times the x of the direction it came from; w: samples that met the back of a surface first
    float4 alongY;    // ... y; w: squares of the luminance of samples
    float4 alongZ;    // ... z; w: samples that saw the sky at once
};

struct RtScene
{
    float4 skyUp;
    float4 skyHorizon;
    float4 skyDown;     // w: 1 glowing surfaces give light, 0 they do not
    uint lightCount;
    uint bounces;       // surfaces a path may visit
    uint candidates;    // lights looked at per place when there are more
    uint seed;
    float rayLength;
    uint emitterCount;       // glowing triangles
    uint firstEmitter;       // in rtTriangles: instance, triangle, share kept (float), the entry to take otherwise
    uint emitterCandidates;  // looked at per place
};
struct RtPortion
{
    uint firstReceiver;
    uint receivers;
    uint firstSample;
    uint samples;
};

[[vk::binding(0, 0)]] ConstantBuffer<RtScene> rtSettings;
[[vk::binding(6, 0)]] StructuredBuffer<RtLight> rtLights;
[[vk::binding(7, 0)]] StructuredBuffer<RtReceiver> rtReceivers;
[[vk::binding(8, 0)]] RWStructuredBuffer<RtResult> rtResults;
[[vk::push_constant]] ConstantBuffer<RtPortion> rtPortion;

float rtLuminance(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }

float3 rtSky(float3 d)
{
    return d.y >= 0.0 ? lerp(rtSettings.skyHorizon.rgb, rtSettings.skyUp.rgb, d.y) : lerp(rtSettings.skyHorizon.rgb, rtSettings.skyDown.rgb, -d.y);
}

float rtRangeWindow(float distanceSq, float range)
{
    const float r = distanceSq / max(range * range, 1e-6);
    const float w = saturate(1.0 - r * r);
    return w * w;
}

// What a light sends to p, before anything is in its way, as meSampleLight of the renderer: `l` towards it.
float3 rtLightAt(RtLight light, float3 p, out float3 l)
{
    const uint type = uint(light.colorType.w);
    const float3 facing = light.directionCos.xyz;
    if (type == 4)
    {
        l = -facing;
        return light.colorType.rgb;
    }
    const float3 center = light.positionRange.xyz;
    const float range = light.positionRange.w;
    if (type == 2 || type == 3)
    {
        const float3 d = p - center;
        float2 q = float2(dot(d, light.right.xyz), dot(d, light.up.xyz));
        if (type == 3)
            q *= min(light.params.x / max(length(q), 1e-6), 1.0);
        else
            q = clamp(q, -light.params.xy, light.params.xy);
        const float3 toLight = center + light.right.xyz * q.x + light.up.xyz * q.y - p;
        const float d2 = max(dot(toLight, toLight), 1e-6);
        l = toLight * rsqrt(d2);
        const bool twoSided = (uint(light.params.w) & 1u) != 0;
        if (!twoSided && dot(d, facing) <= 0.0)
            return 0.0;
        const float c = dot(-l, facing);
        return light.colorType.rgb * (rtRangeWindow(dot(d, d), range) / (d2 + 1.0) * (twoSided ? abs(c) : saturate(c)));
    }
    const float3 toLight = center - p;
    const float d2 = max(dot(toLight, toLight), 1e-4);
    l = toLight * rsqrt(d2);
    float falloff = rtRangeWindow(d2, range) / d2;
    if (type == 1)
    {
        const float s = saturate((dot(-l, facing) - light.directionCos.w) / max(light.params.x - light.directionCos.w, 1e-4));
        falloff *= s * s;
    }
    return light.colorType.rgb * falloff;
}

// The way to a point of the light, for its shadow: soft when the light has a size.
RtRay rtShadowRay(RtLight light, float3 p, float2 u)
{
    const uint type = uint(light.colorType.w);
    RtRay ray;
    ray.origin = p;
    ray.tMin = 0.0;
    if (type == 4)
    {
        float3 t, b;
        rtFrame(-light.directionCos.xyz, t, b);
        const float2 d = rtDisc(u) * light.params.z;
        ray.direction = normalize(-light.directionCos.xyz + t * d.x + b * d.y);
        ray.tMax = rtSettings.rayLength;
        return ray;
    }
    float3 target = light.positionRange.xyz;
    if (type == 2)
        target += light.right.xyz * (light.params.x * (2.0 * u.x - 1.0)) + light.up.xyz * (light.params.y * (2.0 * u.y - 1.0));
    else if (type == 3)
    {
        const float2 d = rtDisc(u) * light.params.x;
        target += light.right.xyz * d.x + light.up.xyz * d.y;
    }
    else
        target += rtSphereDirection(u) * light.params.z;
    ray.direction = target - p;  // t = 1: at the light
    ray.tMax = 0.9999;
    return ray;
}

// The lamps' and the sun's light at a point: one of them, picked by how much it would give (resampled importance
// sampling), with one shadow ray. n = 0: a probe, which takes light from everywhere. `direct`: only lights whose own light
// counts at receivers. Gives the light (times the cosine) and where it comes from.
float3 rtLightsAt(float3 p, float3 n, bool direct, inout RtSampler numbers, out float3 from)
{
    from = 0.0;
    const uint count = rtSettings.lightCount;
    if (count == 0)
        return 0.0;
    const bool all = count <= rtSettings.candidates;
    const uint tries = all ? count : rtSettings.candidates;
    const bool probe = dot(n, n) < 0.5;
    const float2 pick = numbers.next2();
    const float2 u = numbers.next2();
    uint dice = rtHash(asuint(pick.x) ^ (asuint(pick.y) * 0x9E3779B1u));
    float choice = pick.x;
    float sum = 0.0;
    float3 taken = 0.0;
    float takenWeight = 0.0;
    uint takenLight = 0;
    for (uint i = 0; i < tries; ++i)
    {
        uint at = i;
        if (!all)
        {
            dice = rtHash(dice + 0x9E3779B9u);
            at = min(uint(rtUnit(dice) * float(count)), count - 1);
        }
        const RtLight light = rtLights[at];
        if (direct && (uint(light.params.w) & 2u) == 0)
            continue;
        float3 l;
        float3 c = rtLightAt(light, p, l);
        if (!probe)
            c *= saturate(dot(n, l));
        const float weight = rtLuminance(c);
        if (!(weight > 0.0))
            continue;
        sum += weight;
        // keeps each with the chance weight / sum; the number is stretched and used again
        const float chance = weight / sum;
        if (choice < chance)
        {
            taken = c;
            takenWeight = weight;
            takenLight = at;
            from = l;
            choice = choice / chance;
        }
        else
            choice = (choice - chance) / max(1.0 - chance, 1e-6);
        choice = min(choice, 0.99999994);
    }
    if (!(takenWeight > 0.0))
        return 0.0;
    if (rtShadowed(rtShadowRay(rtLights[takenLight], p, u), dice))
        return 0.0;
    return taken * (sum / takenWeight * (float(count) / float(tries)));
}

// How likely a path goes on into direction d (unit) from a surface, per solid angle: around the shading normal n, and what
// would go into the triangle (its side: `face`) is mirrored out of it. A probe's rays go everywhere alike (n = 0).
float rtDensity(float3 n, float3 face, float3 d)
{
    if (dot(n, n) < 0.5)
        return 1.0 / (4.0 * RT_PI);
    const float above = dot(face, d);
    if (above <= 0.0)
        return 0.0;
    return (max(dot(n, d), 0.0) + max(dot(n, d - face * (2.0 * above)), 0.0)) / RT_PI;
}

// The light of glowing surfaces at a point. Paths meet them too: both ways find the same light, and each counts by how
// likely it was to (multiple importance sampling, balance heuristic). So a small bright sign is picked here and a wide
// glowing wall is met, neither gives grains, and nothing counts twice. As with lamps, a few are looked at and one gets the
// shadow ray. In what a path gathers from its next surface on, rtFollow weighs with rtGlowShare.
float3 rtGlowAt(float3 p, float3 n, float3 face, inout RtSampler numbers, out float3 from)
{
    from = 0.0;
    const uint count = rtSettings.emitterCount;
    if (count == 0)
        return 0.0;
    const uint tries = rtSettings.emitterCandidates;
    const float2 pick = numbers.next2();
    const float2 place = numbers.next2();
    uint dice = rtHash(asuint(pick.x) ^ (asuint(place.y) * 0x9E3779B1u));
    float sum = 0.0;
    float takenWeight = 0.0;
    float3 taken = 0.0;
    float3 way = 0.0;
    for (uint i = 0; i < tries; ++i)
    {
        // the same well spread point for all, turned a little further for each
        const float turn = float(i);
        const uint at = min(uint(frac(pick.x + turn / float(tries)) * float(count)), count - 1);
        uint4 entry = rtTriangles[rtSettings.firstEmitter + at];
        if (frac(pick.y + turn * 0.61803399) >= asfloat(entry.z))
            entry = rtTriangles[rtSettings.firstEmitter + entry.w];
        const float2 u = frac(place + turn * float2(0.75487767, 0.56984029));
        const float root = sqrt(u.x);
        const float2 w = float2(root * (1.0 - u.y), root * u.y);

        const RtInstance instance = rtInstances[entry.x];
        const uint4 t = rtTriangles[entry.y];
        const RtMaterial m = rtMaterials[instance.firstMaterial + t.w];
        const float3 a = rtPosition(t.x), b = rtPosition(t.y), c = rtPosition(t.z);
        const float3 to = rtApply(instance.objectToWorld, a * (1.0 - w.x - w.y) + b * w.x + c * w.y, 1.0) - p;
        const float d2 = max(dot(to, to), 1e-12);
        const float3 l = to * rsqrt(d2);
        const float3 side = cross(b - a, c - a);
        const float3 normal = normalize(instance.worldToObject[0].xyz * side.x + instance.worldToObject[1].xyz * side.y + instance.worldToObject[2].xyz * side.z);
        float facing = -dot(normal, l);
        if ((m.flags & ME_RT_TWO_SIDED) != 0)
            facing = abs(facing);
        const float met = rtDensity(n, face, l) * max(facing, 0.0) / d2;  // how likely a path meets it, per square meter
        if (!(met > 0.0))
            continue;
        const float2 uv = rtUv(t.xyz, w);
        float3 light = m.emission * (m.emissionLayer == ME_RT_NONE ? float3(1.0, 1.0, 1.0) : rtTexture(m.emissionLayer, uv).rgb);
        if ((m.flags & (ME_RT_CLIP | ME_RT_COVERAGE)) != 0)
        {
            const float alpha = rtTexture(m.baseLayer, uv).a * m.opacity;
            light *= (m.flags & ME_RT_CLIP) != 0 ? (alpha >= m.cutoff ? 1.0 : 0.0) : saturate(alpha);
        }
        light *= met / (m.glowDensity * float(tries) + met);
        const float weight = rtLuminance(light);
        if (!(weight > 0.0))
            continue;
        sum += weight;
        dice = rtHash(dice + 0x9E3779B9u);
        if (rtUnit(dice) * sum < weight)
        {
            taken = light;
            takenWeight = weight;
            way = to;
            from = l;
        }
    }
    if (!(takenWeight > 0.0))
        return 0.0;
    RtRay ray;
    ray.origin = p;
    ray.direction = way;
    ray.tMin = 0.0;
    ray.tMax = 0.9999;
    if (rtShadowed(ray, dice))
        return 0.0;
    return taken * (sum / takenWeight);
}

// The other half: the share a glowing surface counts when a path meets it, after `density` had chosen the direction.
float rtGlowShare(RtSurface s, float3 direction, float t, float density)
{
    if (rtSettings.emitterCount == 0 || !(s.glowDensity > 0.0) || !(density > 0.0))
        return 1.0;
    const float met = density * max(-dot(direction, s.faceNormal), 0.0) / max(t * t, 1e-12);
    return met / (s.glowDensity * float(rtSettings.emitterCandidates) + met);
}

struct RtPath
{
    float3 light;
    bool sky;   // nothing was met at all
    bool back;  // the first surface was met from behind
};

// The light that comes back along a ray (its direction a unit). `density`: how likely it was chosen (rtDensity), 0: it was
// not a matter of chance.
RtPath rtFollow(RtRay ray, float density, inout RtSampler numbers)
{
    RtPath path;
    path.light = 0.0;
    path.sky = false;
    path.back = false;
    float3 through = 1.0;
    for (uint bounce = 0; bounce < rtSettings.bounces; ++bounce)
    {
        const RtHit hit = rtNearest(ray, rtHash(numbers.seed ^ (numbers.index * 0x9E3779B1u) ^ (bounce << 24)));
        if (hit.t < 0.0)
        {
            path.light += through * rtSky(normalize(ray.direction));
            path.sky = bounce == 0;
            break;
        }
        const RtSurface s = rtSurface(hit, ray.direction);
        if (s.back)
        {
            path.back = bounce == 0;
            break;
        }
        path.light += through * s.emission * rtSettings.skyDown.w * rtGlowShare(s, ray.direction, hit.t, density);
        through *= s.baseColor;
        const float most = max(through.x, max(through.y, through.z));
        if (!(most > 0.0))
            break;
        const float3 p = rtLeave(s.position, s.faceNormal);
        float3 from;
        path.light += through * rtLightsAt(p, s.normal, false, numbers, from);
        // (a path that ends here would not have met them either)
        if (bounce + 1 < rtSettings.bounces)
            path.light += through * rtGlowAt(p, s.normal, s.faceNormal, numbers, from);
        const float2 u = numbers.next2();
        // dim paths end by chance, the others carry their share
        if (bounce >= 2)
        {
            const float go = clamp(most, 0.05, 0.98);
            if (rtUnit(rtHash(rtHashCombine(numbers.seed, numbers.index) + bounce)) >= go)
                break;
            through /= go;
        }
        ray.origin = p;
        ray.tMin = 0.0;
        ray.direction = rtCosineDirection(s.normal, u);
        // a smooth normal can point the way into the triangle: mirrored out of it
        const float into = dot(ray.direction, s.faceNormal);
        if (into < 0.0)
            ray.direction -= s.faceNormal * (2.0 * into);
        ray.tMax = rtSettings.rayLength;
        density = rtDensity(s.normal, s.faceNormal, ray.direction);
    }
    return path;
}

void rtAdd(inout RtResult sum, float3 light, float3 from)
{
    sum.light.rgb += light;
    sum.alongX.rgb += light * from.x;
    sum.alongY.rgb += light * from.y;
    sum.alongZ.rgb += light * from.z;
}

void rtSample(RtReceiver receiver, uint index, inout RtResult sum)
{
    RtSampler numbers;
    numbers.index = index;
    numbers.seed = rtHash(rtHashCombine(rtSettings.seed, receiver.seed));
    numbers.pair = 0;
    RtRay ray;
    ray.origin = receiver.position;
    ray.direction = receiver.direction;
    ray.tMin = 0.0;
    ray.tMax = rtSettings.rayLength;
    float3 total = 0.0;
    float density = 0.0;
    if (receiver.kind != 2)
    {
        const bool surface = receiver.kind == 0;
        const float3 n = surface ? receiver.direction : float3(0.0, 0.0, 0.0);
        if (surface)
            ray.origin = rtLeave(receiver.position, n);
        const float2 u = numbers.next2();
        ray.direction = surface ? rtCosineDirection(n, u) : rtSphereDirection(u);
        float3 from;
        // a lamp's light comes from one direction: over the whole sphere, that is a quarter of it on average (it lights a
        // surface facing it to its intensity, a sky of radiance 1 lights it to 1)
        const float3 direct = rtLightsAt(ray.origin, n, true, numbers, from) * (surface ? 1.0 : 0.25);
        rtAdd(sum, direct, from);
        total = direct;
        density = rtDensity(n, n, ray.direction);
        if (rtSettings.bounces > 0)
        {
            const float3 glow = rtGlowAt(ray.origin, n, n, numbers, from);
            rtAdd(sum, glow, from);
            total += glow;
        }
    }
    const RtPath path = rtFollow(ray, density, numbers);
    rtAdd(sum, path.light, normalize(ray.direction));
    total += path.light;
    const float y = rtLuminance(total);
    sum.light.w += 1.0;
    sum.alongX.w += path.back ? 1.0 : 0.0;
    sum.alongY.w += y * y;
    sum.alongZ.w += path.sky ? 1.0 : 0.0;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void csPathTrace(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= rtPortion.receivers)
        return;
    const uint at = rtPortion.firstReceiver + id.x;
    const RtReceiver receiver = rtReceivers[at];
    RtResult sum;
    sum.light = 0.0;
    sum.alongX = 0.0;
    sum.alongY = 0.0;
    sum.alongZ = 0.0;
    if (rtPortion.firstSample > 0)
        sum = rtResults[at];
    for (uint i = 0; i < rtPortion.samples; ++i)
        rtSample(receiver, rtPortion.firstSample + i, sum);
    rtResults[at] = sum;
}

// The same with a group per receiver, whose threads share its samples. One after the other they would keep a card waiting for a
// few threads: what a few probes need takes a fraction of the time this way.
static const uint RT_WIDE = 64;
groupshared RtResult rtParts[RT_WIDE];

[shader("compute")]
[numthreads(64, 1, 1)]
void csPathTraceWide(uint3 group : SV_GroupID, uint thread : SV_GroupIndex)
{
    const uint at = rtPortion.firstReceiver + group.x;
    const RtReceiver receiver = rtReceivers[at];
    RtResult sum;
    sum.light = 0.0;
    sum.alongX = 0.0;
    sum.alongY = 0.0;
    sum.alongZ = 0.0;
    for (uint i = thread; i < rtPortion.samples; i += RT_WIDE)
        rtSample(receiver, rtPortion.firstSample + i, sum);
    rtParts[thread] = sum;
    GroupMemoryBarrierWithGroupSync();
    if (thread != 0)
        return;
    if (rtPortion.firstSample > 0)
        sum = rtResults[at];
    else
    {
        sum.light = 0.0;
        sum.alongX = 0.0;
        sum.alongY = 0.0;
        sum.alongZ = 0.0;
    }
    for (uint t = 0; t < RT_WIDE; ++t)
    {
        sum.light += rtParts[t].light;
        sum.alongX += rtParts[t].alongX;
        sum.alongY += rtParts[t].alongY;
        sum.alongZ += rtParts[t].alongZ;
    }
    rtResults[at] = sum;
}

// How much of the lights that have a channel is visible from receivers (shadow masks): light counts the rays that arrive,
// alongX all of them.
[shader("compute")]
[numthreads(64, 1, 1)]
void csLightVisibility(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= rtPortion.receivers)
        return;
    const uint at = rtPortion.firstReceiver + id.x;
    const RtReceiver receiver = rtReceivers[at];
    const float3 p = rtLeave(receiver.position, receiver.direction);
    float4 seen = 0.0, rays = 0.0;
    if (rtPortion.firstSample > 0)
    {
        seen = rtResults[at].light;
        rays = rtResults[at].alongX;
    }
    for (uint i = 0; i < rtSettings.lightCount; ++i)
    {
        const RtLight light = rtLights[i];
        const uint channel = uint(light.params.w) >> 2;
        float3 l;
        if (channel == 0 || !(rtLuminance(rtLightAt(light, p, l)) > 0.0))
            continue;
        const uint seed = rtHash(rtHashCombine(rtHashCombine(rtSettings.seed, receiver.seed), i));
        for (uint s = 0; s < rtPortion.samples; ++s)
        {
            RtSampler numbers;
            numbers.index = rtPortion.firstSample + s;
            numbers.seed = seed;
            numbers.pair = 0;
            const bool blocked = rtShadowed(rtShadowRay(light, p, numbers.next2()), rtHash(seed ^ (numbers.index * 0x9E3779B1u)));
            seen[channel - 1] += blocked ? 0.0 : 1.0;
            rays[channel - 1] += 1.0;
        }
    }
    RtResult sum;
    sum.light = seen;
    sum.alongX = rays;
    sum.alongY = 0.0;
    sum.alongZ = 0.0;
    rtResults[at] = sum;
}
