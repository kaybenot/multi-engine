// Rays for screen-space global illumination (docs/design/ssgi.md, section 26): the light that arrives at the probes of its memory of light
// (me.render.universal: me_lightmemory.slang, ssgimemory.slang), from the scene itself itself. A direction the picture cannot answer then gets the light that is there, not a guess.
//
//   csLiveMemory   an eighth of the probes a frame, 64 other rays each time, averaged over MEMORY_TURNS of them (few that are always the same would
//                  hit a small sunlit place from one probe and miss it from the next). What a ray meets is lit by the sun and a lamp, with a ray each, and by one of the probes around it: every bounce
#include "me_live.slang"
#include "me_lightmemory.slang"

[[vk::binding(21, 1)]] [[vk::image_format("rgba16f")]] RWTexture3D<float4> probeGrid;
[[vk::binding(22, 1)]] [[vk::image_format("rgba16f")]] RWTexture3D<float4> probeDistances;  // meMemoryDistanceTexel

static const uint MEMORY_RAYS = 64;
static const float MEMORY_TURNS = 64.0;
static const uint MEMORY_CYCLE = 32;  // turns after which a probe's rays are the same again: its light comes to rest, instead of wandering
                                      // with the few of them that hit a small sunlit place
static const float MEMORY_QUICK = 4.0;  // turns of the average that notices a change of the light
struct MemoryRay
{
    float3 light;  // YCoCg, nits
    float sky, inside;
    float distance;  // m, up to ME_MEMORY_FAR probe spacings
};
groupshared MemoryRay gMemory[MEMORY_RAYS];
groupshared float gTurns;

// Which turn of its cycle a probe has.
uint memoryTurn(uint seed) { return (seed + (lp.table.z >> 3u)) % MEMORY_CYCLE; }

// Evenly over the sphere, other ones for every probe and turn.
float3 memoryDirection(uint i, uint seed)
{
    const uint turn = (seed % 2039u) * MEMORY_CYCLE + memoryTurn(seed);
    const float z = 1.0 - (float(i) + frac(float(turn) * 0.7548776662)) * (2.0 / float(MEMORY_RAYS)), r = sqrt(max(1.0 - z * z, 0.0));
    const float around = 2.399963 * float(i) + frac(float(turn) * 0.5698402910) * 6.2831853;
    return float3(cos(around) * r, z, sin(around) * r);
}

// The light other surfaces send to a surface: one of the eight probes around it, picked by how near they are, that sees the place.
float3 memoryBounced(float3 p, float3 n, inout LiveRandom random)
{
    for (int level = 0; level < ME_MEMORY_LEVELS; ++level)
    {
        const float size = meFrame.lightMemory.w * float(1 << level);
        const float3 at = (p + n * (0.25 * size) + meFrame.lightMemory.xyz) / size - 0.5;
        const float3 first = meFrame.lightMemoryCorner[level].xyz;
        if (any(at < first) || any(at > first + float(ME_MEMORY_PROBES - 1)))
            continue;
        const int3 base = int3(floor(at));
        const float3 f = at - float3(base);
        float weight[8], all = 0.0;
        for (int i = 0; i < 8; ++i)
        {
            const int3 o = int3(i & 1, (i >> 1) & 1, i >> 2);
            const float3 t = select(o == 1, f, 1.0 - f);
            const float3 to = (float3(base + o) + 0.5) * size - meFrame.lightMemory.xyz - p;
            weight[i] = t.x * t.y * t.z * saturate(2.0 * dot(to, n) / size + 0.2) * probeGrid[meMemoryProbeTexel(base + o, level, 1)].w;
            all += weight[i];
        }
        for (int k = 0; k < 3 && all > 1e-4; ++k)
        {
            float pick = random.next() * all;
            int taken = 0;
            for (int i = 0; i < 8; ++i)
            {
                if (weight[i] <= 0.0)
                    continue;
                taken = i;
                pick -= weight[i];
                if (pick <= 0.0)
                    break;
            }
            const int3 cell = base + int3(taken & 1, (taken >> 1) & 1, taken >> 2);
            if (liveClear(p, (float3(cell) + 0.5) * size - meFrame.lightMemory.xyz))
            {
                const float4 light = probeGrid[meMemoryProbeTexel(cell, level, 0)];
                const float2 chroma = probeGrid[meMemoryProbeTexel(cell, level, 1)].xy;
                const float arrives = max(dot(light, float4(0.282095, (2.0 / 3.0) * 0.488603 * n)), 0.0);
                return max(meYCoCgToRgb(float3(arrives, chroma * (arrives / max(light.x, 1e-6)))), 0.0);
            }
            all -= weight[taken];
            weight[taken] = 0.0;
        }
        return 0.0;
    }
    return 0.0;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void csLiveMemory(uint3 group : SV_GroupID, uint thread : SV_GroupThreadID)
{
    const uint index = group.x * 8u + (lp.table.z & 7u);
    const int side = ME_MEMORY_PROBES;
    const int3 place = int3(int(index) % side, (int(index) / side) % side, (int(index) / (side * side)) % side);
    const int level = int(index) / (side * side * side);
    const int3 corner = int3(round(meFrame.lightMemoryCorner[level].xyz));
    const int3 cell = corner + ((place - corner) & (side - 1));
    const float size = meFrame.lightMemory.w * float(1 << level);
    const uint seed = liveHash(uint(cell.x) * 73856093u ^ uint(cell.y) * 19349663u ^ uint(cell.z) * 83492791u ^ uint(level) * 977u);
    const float3 from = (float3(cell) + 0.5) * size - meFrame.lightMemory.xyz, direction = memoryDirection(thread, seed);

    MemoryRay ray;
    ray.light = 0.0;
    ray.sky = ray.inside = 0.0;
    ray.distance = ME_MEMORY_FAR * size;
    LiveRandom random = liveRandom(seed + thread, memoryTurn(seed));
    const LiveHit h = liveTrace(from, direction, 0.0, lp.trace.y);
    if (h.t < 0.0)
    {
        ray.sky = 1.0;
        ray.light = meRgbToYCoCg(liveSky(direction) * meFrame.exposure.y);
    }
    else
    {
        const LiveSurface s = liveSurface(h, from, direction, h.t * 0.25);
        ray.distance = min(h.t, ray.distance);
        if (s.back)
        {
            ray.inside = 1.0;
            ray.distance *= 0.2;  // (from inside a wall it sees nothing)
        }
        else
        {
            const float3 p = s.position + s.face * (0.002 + 0.0005 * h.t);
            const float3 arrives = liveSunLight(p, s.normal, random.next2()) + liveLampLight(p, s.normal, uint(lp.cache.w), random) + memoryBounced(p, s.normal, random);
            const float3 light = s.color * arrives * lp.history.w + s.emission * meFrame.exposure.y;
            ray.light = meRgbToYCoCg(select(isfinite(light), min(light, 60000.0), 0.0));
        }
    }
    gMemory[thread] = ray;
    const int3 at = meMemoryProbeTexel(cell, level, 0), part = int3(0, 0, ME_MEMORY_PROBES * ME_MEMORY_LEVELS);
    if (thread == 0u)
        gTurns = probeGrid[at + part].w > 0.0 ? clamp(probeGrid[at + 2 * part].x, 0.0, MEMORY_TURNS - 1.0) : 0.0;
    GroupMemoryBarrierWithGroupSync();
    const float turns = gTurns;
    // how far it sees: a texel for each thread, from the rays around its direction
    const int2 texel = int2(thread % uint(ME_MEMORY_OCTA), thread / uint(ME_MEMORY_OCTA));
    const float3 toward = meOctDecode((float2(texel) + 0.5) / float(ME_MEMORY_OCTA));
    float3 seen = 0.0;
    for (uint j = 0; j < MEMORY_RAYS; ++j)
    {
        const float w = pow(saturate(dot(toward, memoryDirection(j, seed))), 32.0), d = gMemory[j].distance;
        seen += w * float3(d, d * d, 1.0);
    }
    if (seen.z > 1e-4)
    {
        const int3 d = meMemoryDistanceTexel(cell, level, texel);
        const float4 now = float4(seen.xy / seen.z, 0.0, 0.0);
        probeDistances[d] = turns > 0.0 ? lerp(probeDistances[d], now, 1.0 / (turns + 1.0)) : now;  // (at first there is anything in it)
    }
    if (thread != 0u)
        return;
    float4 light = 0.0;
    float2 chroma = 0.0;
    float sky = 0.0, inside = 0.0;
    for (uint i = 0; i < MEMORY_RAYS; ++i)
    {
        const float4 basis = float4(0.282095, 0.488603 * memoryDirection(i, seed)) * (4.0 * LIVE_PI / float(MEMORY_RAYS));
        light += gMemory[i].light.x * basis;
        chroma += gMemory[i].light.yz * basis.x;
        sky += gMemory[i].sky / float(MEMORY_RAYS);
        inside += gMemory[i].inside / float(MEMORY_RAYS);
    }
    float4 about = float4(chroma, sky, clamp(1.0 - 4.0 * inside, 0.001, 1.0));
    const float4 had = probeGrid[at + part];
    // A lamp switched, a door opened: the light of the last few turns is another one than before, by more than their own chance.
    const float4 watched = probeGrid[at + 2 * part];  // y = the light of the last turns, z = how much a turn differs from the average
    const float before = max(probeGrid[at].x, 0.0), off = light.x - before;
    float quick = light.x, differs = abs(off), rate = 1.0 / (turns + 1.0);
    if (turns > 0.0)
    {
        quick = lerp(watched.y, light.x, 1.0 / min(turns + 1.0, MEMORY_QUICK));
        differs = sqrt(lerp(watched.z * watched.z, off * off, 1.0 / min(turns + 1.0, float(MEMORY_CYCLE))));
        if (turns >= MEMORY_QUICK && abs(quick - before) > 4.0 * differs / sqrt(2.0 * MEMORY_QUICK - 1.0) + 0.1 * before)
            rate = 1.0 / MEMORY_QUICK;
        light = lerp(probeGrid[at], light, rate);
        about = lerp(had, about, rate);
    }
    const float counted = min(turns, 1.0 / rate - 1.0);
    probeGrid[at] = clamp(light, -60000.0, 60000.0);
    probeGrid[at + part] = clamp(about, -60000.0, 60000.0);
    // (the first turns do not know the light that comes over several surfaces yet: newer ones count more, until it has settled)
    probeGrid[at + 2 * part] = float4(counted + (counted < 3.0 ? 1.0 : 0.5), clamp(quick, 0.0, 60000.0), min(differs, 60000.0), 0.0);
}
