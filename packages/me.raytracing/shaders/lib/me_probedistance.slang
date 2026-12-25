// How far places in the air see (include/me/raytracing/DistanceTracer.h): a small octahedral map per place of
// how near what stands around it is, and which of its 26 neighbours in the grid it sees. Directions are in the axes of the grid.
#pragma once
#include "me_rays.slang"
#include "me_raysampling.slang"

static const uint DISTANCE_SIDE = 13;  // DistanceResult::kSide

struct DistanceSettings
{
    float4 axes[3];  // the grid's, in the scene; axes[0].w = reach (steps), axes[1].w = rays per side of a texel
};
struct DistancePlace
{
    float3 position;
    float step;
};
struct DistanceResult
{
    float nearness[DISTANCE_SIDE * DISTANCE_SIDE];
    uint free;
    uint back;
};
struct DistancePortion
{
    uint first;
    uint count;
};

[[vk::binding(0, 0)]] ConstantBuffer<DistanceSettings> settings;
[[vk::binding(6, 0)]] StructuredBuffer<DistancePlace> places;
[[vk::binding(7, 0)]] RWStructuredBuffer<DistanceResult> results;
[[vk::push_constant]] ConstantBuffer<DistancePortion> portion;

float3 octaDirection(float2 uv)
{
    const float2 f = uv * 2.0 - 1.0;
    float3 d = float3(f.x, f.y, 1.0 - abs(f.x) - abs(f.y));
    const float t = saturate(-d.z);
    d.x += d.x >= 0.0 ? -t : t;
    d.y += d.y >= 0.0 ? -t : t;
    return normalize(d);
}
// Where a texel of the map keeps its sum: on the map's edges two (at its corners four) stand for one direction.
uint texelAt(int2 p)
{
    const int last = int(DISTANCE_SIDE) - 1;
    if (p.x == 0 || p.x == last)
        p.y = min(p.y, last - p.y);
    if (p.y == 0 || p.y == last)
        p.x = min(p.x, last - p.x);
    return uint(p.y) * DISTANCE_SIDE + uint(p.x);
}
float3 toScene(float3 v) { return settings.axes[0].xyz * v.x + settings.axes[1].xyz * v.y + settings.axes[2].xyz * v.z; }

[shader("compute")]
[numthreads(8, 1, 1)]
void csProbeDistance(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= portion.count)
        return;
    const uint at = portion.first + id.x;
    const DistancePlace place = places[at];
    const float reach = settings.axes[0].w * place.step;
    const uint side = uint(settings.axes[1].w);
    DistanceResult r;
    float back = 0.0;
    RtRay ray;
    ray.origin = place.position;
    ray.tMin = 0.0;
    // Every ray counts for the texels bilinear filtering blends at its place in the map: from these
    // sums DistanceTracer.cpp finds the texels that give, filtered, what the rays met.
    float sums[DISTANCE_SIDE * DISTANCE_SIDE];
    for (uint t = 0; t < DISTANCE_SIDE * DISTANCE_SIDE; ++t)
        sums[t] = 0.0;
    const uint across = side * (DISTANCE_SIDE - 1);
    for (uint i = 0; i < across * across; ++i)
    {
        const float2 uv = (float2(float(i % across), float(i / across)) + 0.5) / float(across);
        const float3 d = octaDirection(uv);
        ray.direction = toScene(d);
        ray.tMax = reach;
        const RtHit hit = rtNearest(ray, rtHash(at * 0x9E3779B1u + i));
        const float steps = (hit.t < 0.0 ? reach : min(hit.t, reach)) / place.step;
        const float near = 1.0 / max(steps * (abs(d.x) + abs(d.y) + abs(d.z)), 0.01);
        const float2 p = uv * float(DISTANCE_SIDE - 1);
        const float2 lo = floor(p), f = p - lo;
        for (uint c = 0; c < 4; ++c)
        {
            const int2 corner = int2(int(c & 1), int(c >> 1));
            sums[texelAt(int2(lo) + corner)] += near * (corner.x == 0 ? 1.0 - f.x : f.x) * (corner.y == 0 ? 1.0 - f.y : f.y);
        }
        if (hit.t >= 0.0 && rtSurface(hit, ray.direction).back)
            back += 1.0;
    }
    for (uint t2 = 0; t2 < DISTANCE_SIDE * DISTANCE_SIDE; ++t2)
        r.nearness[t2] = sums[t2];
    r.free = 0;
    for (uint n = 0; n < 27; ++n)
    {
        if (n == 13)
            continue;
        const float3 step = float3(float(n % 3), float((n / 3) % 3), float(n / 9)) - 1.0;
        ray.direction = toScene(step) * place.step;
        ray.tMax = 1.0;
        if (!rtBlocked(ray, rtHash(at * 27u + n)))
            r.free |= 1u << n;
    }
    r.back = uint(back / float(across * across) * 65535.0 + 0.5);
    results[at] = r;
}
