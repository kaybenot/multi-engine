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

// A group per place, whose threads share its rays: the squares between four texels, each with side x side rays. One thread for
// all of them would keep the card waiting for thousands of rays one after the other, however few places there are.
static const uint CELLS = (DISTANCE_SIDE - 1) * (DISTANCE_SIDE - 1);
static const uint THREADS = 72;
groupshared float4 cellSums[CELLS];  // of its rays, for its texels (0, 0), (1, 0), (0, 1), (1, 1)
groupshared uint cellBacks[CELLS];
groupshared uint seen[27];

[shader("compute")]
[numthreads(72, 1, 1)]
void csProbeDistance(uint3 group : SV_GroupID, uint thread : SV_GroupIndex)
{
    const uint at = portion.first + group.x;
    const DistancePlace place = places[at];
    const float reach = settings.axes[0].w * place.step;
    const uint side = uint(settings.axes[1].w);
    const uint across = side * (DISTANCE_SIDE - 1);
    RtRay ray;
    ray.origin = place.position;
    ray.tMin = 0.0;
    // Every ray counts for the texels bilinear filtering blends at its place in the map: from these
    // sums DistanceTracer.cpp finds the texels that give, filtered, what the rays met.
    for (uint cell = thread; cell < CELLS; cell += THREADS)
    {
        const uint2 corner = uint2(cell % (DISTANCE_SIDE - 1), cell / (DISTANCE_SIDE - 1));
        float4 sums = 0.0;
        uint backs = 0;
        for (uint r = 0; r < side * side; ++r)
        {
            const float2 f = (float2(float(r % side), float(r / side)) + 0.5) / float(side);
            const float3 d = octaDirection((float2(corner) + f) / float(DISTANCE_SIDE - 1));
            ray.direction = toScene(d);
            ray.tMax = reach;
            const uint i = (corner.y * side + r / side) * across + corner.x * side + r % side;
            const RtHit hit = rtNearest(ray, rtHash(at * 0x9E3779B1u + i));
            const float steps = (hit.t < 0.0 ? reach : min(hit.t, reach)) / place.step;
            const float near = 1.0 / max(steps * (abs(d.x) + abs(d.y) + abs(d.z)), 0.01);
            sums += near * float4((1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y), (1.0 - f.x) * f.y, f.x * f.y);
            if (hit.t >= 0.0 && rtSurface(hit, ray.direction).back)
                ++backs;
        }
        cellSums[cell] = sums;
        cellBacks[cell] = backs;
    }
    if (thread < 27)
    {
        bool open = false;
        if (thread != 13)
        {
            const float3 step = float3(float(thread % 3), float((thread / 3) % 3), float(thread / 9)) - 1.0;
            ray.direction = toScene(step) * place.step;
            ray.tMax = 1.0;
            open = !rtBlocked(ray, rtHash(at * 27u + thread));
        }
        seen[thread] = open ? 1u : 0u;
    }
    GroupMemoryBarrierWithGroupSync();
    if (thread != 0)
        return;
    DistanceResult result;
    for (uint t = 0; t < DISTANCE_SIDE * DISTANCE_SIDE; ++t)
        result.nearness[t] = 0.0;
    uint back = 0;
    for (uint c = 0; c < CELLS; ++c)
    {
        const int2 corner = int2(int(c % (DISTANCE_SIDE - 1)), int(c / (DISTANCE_SIDE - 1)));
        const float4 sums = cellSums[c];
        result.nearness[texelAt(corner)] += sums.x;
        result.nearness[texelAt(corner + int2(1, 0))] += sums.y;
        result.nearness[texelAt(corner + int2(0, 1))] += sums.z;
        result.nearness[texelAt(corner + int2(1, 1))] += sums.w;
        back += cellBacks[c];
    }
    result.free = 0;
    for (uint n = 0; n < 27; ++n)
        result.free |= seen[n] << n;
    result.back = uint(float(back) / float(across * across) * 65535.0 + 0.5);
    results[at] = result;
}
