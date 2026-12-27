// Rays for screen-space global illumination (docs/design/ssgi.md, section 26): the light that arrives at the probes of its memory of light
// (me.render.universal: me_lightmemory.slang, ssgimemory.slang), from the scene itself itself. A direction the picture cannot answer then gets the light that is there, not a guess.
//
//   csLiveMemory   an eighth of the probes a frame, 64 other rays each time, averaged over MEMORY_CYCLE of them (few that are always the same would
//                  hit a small sunlit place from one probe and miss it from the next). What a ray meets is lit by the sun and a lamp, with a ray each, and by one of the probes around it: every bounce
#include "me_live.slang"
#include "me_lightmemory.slang"

[[vk::binding(23, 1)]] [[vk::image_format("rgba16f")]] RWTexture3D<float4> probeGrid;
[[vk::binding(24, 1)]] [[vk::image_format("rgba16f")]] RWTexture3D<float4> probeDistances;  // meMemoryDistanceTexel

static const uint MEMORY_RAYS = 64;
static const uint MEMORY_CYCLE = 32;    // turns after which a probe's rays are the same again. The light it shows is the mean of a whole
                                        // cycle, which does not change while nothing in the scene does
static const float MEMORY_TURNS = 256.0;  // counted at most: how far a probe sees is averaged over as many
static const uint MEMORY_CHANGED = 3;     // turns in a row that must find another light than a cycle ago, before it is taken for a change
struct MemoryRay
{
    float3 light;  // YCoCg, nits
    float sky, inside;
    float distance;  // m, up to ME_MEMORY_FAR probe spacings
};
groupshared MemoryRay gMemory[MEMORY_RAYS];
groupshared float gTurns;

// Where a probe keeps what its turns found, behind the distances: light, and what probeGrid has in its second part.
int3 memoryKept(int3 cell, int level, uint turn, uint part)
{
    const uint i = 2u * turn + part;
    return meMemoryDistanceTexel(cell, level, int2(i % uint(ME_MEMORY_OCTA), i / uint(ME_MEMORY_OCTA))) + int3(0, 0, ME_MEMORY_PROBES * ME_MEMORY_LEVELS);
}

static uint memoryTurn;  // which turn of its cycle the probe has: it counts itself, as in its first frames it has several of them

// Evenly over the sphere, other ones for every probe and turn.
float3 memoryDirection(uint i, uint seed)
{
    const uint turn = (seed % 2039u) * MEMORY_CYCLE + memoryTurn;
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

// Do the probes beside one see the light change the same way? Their turns in a row (below 0: less light), of those that can tell.
bool memoryAgrees(int3 cell, int level, bool more)
{
    const int3 corner = int3(round(meFrame.lightMemoryCorner[level].xyz)), part = int3(0, 0, ME_MEMORY_PROBES * ME_MEMORY_LEVELS);
    float same = 0.0, asked = 0.0;
    for (int i = 0; i < 6; ++i)
    {
        int3 beside = cell;
        beside[i >> 1] += (i & 1) != 0 ? 1 : -1;
        if (any(beside < corner) || any(beside >= corner + ME_MEMORY_PROBES))
            continue;
        const int3 at = meMemoryProbeTexel(beside, level, 0);
        if (probeGrid[at + part].w < 0.1 || probeGrid[at + 2 * part].x < float(MEMORY_CYCLE))
            continue;
        const float changed = probeGrid[at + 2 * part].y;
        asked += 1.0;
        same += (more ? changed : -changed) >= 2.0 ? 1.0 : 0.0;
    }
    return same >= 0.6 * asked;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void csLiveMemory(uint3 group : SV_GroupID, uint thread : SV_GroupThreadID)
{
    const uint index = group.x;
    const int side = ME_MEMORY_PROBES;
    const int3 place = int3(int(index) % side, (int(index) / side) % side, (int(index) / (side * side)) % side);
    const int level = int(index) / (side * side * side);
    const int3 corner = int3(round(meFrame.lightMemoryCorner[level].xyz));
    const int3 cell = corner + ((place - corner) & (side - 1));
    const int3 at = meMemoryProbeTexel(cell, level, 0), part = int3(0, 0, ME_MEMORY_PROBES * ME_MEMORY_LEVELS);
    // An eighth of the probes has its turn in a frame. One that is new has it in every frame until its cycle is whole: in half a second
    // instead of four it knows all the light it will ever find, before anyone has stopped to look at it.
    const float met = probeGrid[at + 2 * part].z;
    if (met >= float(MEMORY_CYCLE) && (index & 7u) != (lp.table.z & 7u))
        return;
    memoryTurn = min(uint(max(probeGrid[at + 2 * part].w, 0.0) + 0.5), MEMORY_CYCLE - 1u);
    const float size = meFrame.lightMemory.w * float(1 << level);
    const uint seed = liveHash(uint(cell.x) * 73856093u ^ uint(cell.y) * 19349663u ^ uint(cell.z) * 83492791u ^ uint(level) * 977u);
    const float3 from = (float3(cell) + 0.5) * size - meFrame.lightMemory.xyz, direction = memoryDirection(thread, seed);

    MemoryRay ray;
    ray.light = 0.0;
    ray.sky = ray.inside = 0.0;
    ray.distance = ME_MEMORY_FAR * size;
    LiveRandom random = liveRandom(seed + thread, memoryTurn);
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
    float sky = 0.0, inside = 0.0, under = 0.0;
    for (uint i = 0; i < MEMORY_RAYS; ++i)
    {
        const float4 basis = float4(0.282095, 0.488603 * memoryDirection(i, seed)) * (4.0 * LIVE_PI / float(MEMORY_RAYS));
        light += gMemory[i].light.x * basis;
        chroma += gMemory[i].light.yz * basis.x;
        sky += gMemory[i].sky / float(MEMORY_RAYS);
        inside += gMemory[i].inside / float(MEMORY_RAYS);
        under += memoryDirection(i, seed).y < -0.2 ? gMemory[i].sky / (0.4 * float(MEMORY_RAYS)) : 0.0;
    }
    // One that sees the sky beneath it is under the ground or beyond the edge of the world: as bright as day, and beside the thin floor of a
    // hall it lit up the foot of every wall. It counts only where there is no other.
    const float valid = clamp(1.0 - 4.0 * inside, 0.001, 1.0) * lerp(1.0, 0.002, smoothstep(0.2, 0.5, under));
    float4 about = float4(chroma, sky, valid);
    // How many turns in a row the same rays found more light (or less: below 0) than a cycle ago.
    const float watched = probeGrid[at + 2 * part].y;
    const uint turn = memoryTurn;
    const float cycle = float(MEMORY_CYCLE);
    const float ago = turns >= cycle ? probeDistances[memoryKept(cell, level, turn, 0)].x : light.x;
    light = clamp(light, -60000.0, 60000.0);
    about = clamp(about, -60000.0, 60000.0);
    probeDistances[memoryKept(cell, level, turn, 0)] = light;
    probeDistances[memoryKept(cell, level, turn, 1)] = about;
    // A lamp switched, a door opened: every turn finds more light than the same rays did a cycle ago, or every turn finds less. What was
    // found before the change is then brought to what it would be now. One turn that finds other light is no change: a leaf in the wind
    // lets a ray through to the sun or not. Nor are three in a row of one probe alone, which a whole tree in the wind brings about every few
    // seconds: a lamp changes the light of those beside it as well. (Once the mean was thrown away for that. The few turns after it are a poor guess where one ray
    // in hundreds brings most of the light, as in a dark hall: a wall lit up in an instant, long after the camera had stopped.)
    float counted = turns + 1.0, changed = 0.0;
    if (turns >= cycle && abs(light.x - ago) > 0.2 * max(light.x, ago))
    {
        const bool more = light.x > ago;
        changed = more ? max(watched, 0.0) + 1.0 : min(watched, 0.0) - 1.0;
        const uint since = min(uint(abs(changed)), MEMORY_CYCLE);
        if (since >= MEMORY_CHANGED && memoryAgrees(cell, level, more))
        {
            counted = min(counted, 1.5 * cycle);  // (how far it sees follows faster as well)
            // from next to nothing no factor leads to the light of a lamp: what the turns since the change found stands in
            const bool anew = ago < 0.25 * light.x;
            float4 newer = 0.0, newerAbout = 0.0;
            for (uint n = 0; n < since && anew; ++n)
            {
                const uint k = (turn + MEMORY_CYCLE - n) % MEMORY_CYCLE;
                newer += (k == turn ? light : probeDistances[memoryKept(cell, level, k, 0)]) / float(since);
                newerAbout += (k == turn ? about : probeDistances[memoryKept(cell, level, k, 1)]) / float(since);
            }
            const float scale = lerp(1.0, light.x / max(ago, 1e-6), 0.5);
            for (uint o = since; o < MEMORY_CYCLE; ++o)
            {
                const uint k = (turn + MEMORY_CYCLE - o) % MEMORY_CYCLE;
                const int3 keptLight = memoryKept(cell, level, k, 0), keptAbout = memoryKept(cell, level, k, 1);
                if (anew)
                {
                    probeDistances[keptLight] = newer;
                    probeDistances[keptAbout] = newerAbout;
                }
                else
                {
                    const float4 before = probeDistances[keptAbout];
                    probeDistances[keptLight] = probeDistances[keptLight] * scale;
                    probeDistances[keptAbout] = float4(before.xy * scale, before.zw);
                }
            }
        }
    }
    if (counted > cycle)
    {
        const float4 shown = probeGrid[at], shownAbout = probeGrid[at + part];
        light = about = 0.0;
        for (uint k = 0; k < MEMORY_CYCLE; ++k)
        {
            light += probeDistances[memoryKept(cell, level, k, 0)] / cycle;
            about += probeDistances[memoryKept(cell, level, k, 1)] / cycle;
        }
        // Towards it bit by bit. The first whole cycle, or a change three turns have seen, can lie far from what was shown: in one step a
        // wall lights up at once, long after what caused it.
        const float rate = changed != 0.0 ? 0.35 : 0.2;
        light = lerp(shown, light, rate);
        about = lerp(shownAbout, about, rate);
    }
    else if (turns > 0.0)
    {
        // (the first turns do not know the light that comes over several surfaces yet: newer ones count more)
        const float rate = 1.0 / (counted < 4.0 ? counted : 2.0 + 0.5 * counted);
        light = lerp(probeGrid[at], light, rate);
        about = lerp(probeGrid[at + part], about, rate);
    }
    probeGrid[at] = light;
    probeGrid[at + part] = about;
    probeGrid[at + 2 * part] = float4(min(counted, MEMORY_TURNS), changed, min(met + 1.0, cycle), float((turn + 1u) % MEMORY_CYCLE));
}
