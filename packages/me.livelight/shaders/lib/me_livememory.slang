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
static const float MEMORY_CHANGED = 2.0;  // turns in a row that find another light than a cycle ago: then it is measured anew
static const uint MEMORY_ALL = uint(ME_MEMORY_PROBES * ME_MEMORY_PROBES * ME_MEMORY_PROBES * ME_MEMORY_HOME);  // (of those that ride along most are never asked)
static const uint MEMORY_EXTRA = MEMORY_ALL / 4;  // probes that may have a turn out of their turn in one frame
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

// Where a probe is, in render space.
float3 memoryPlace(int3 cell, int level)
{
    const float3 at = (float3(cell) + 0.5) * meMemorySize(level);
    return level == ME_MEMORY_HOME ? meMemoryFromHome(at) : at - meFrame.lightMemory.xyz;
}

// The light other surfaces send to a surface: one of the eight probes around it, picked by how near they are, that sees the place.
float3 memoryBounced(float3 p, float3 n, inout LiveRandom random)
{
    const float3 atHome = meMemoryToHome(p);
    for (int k = meMemoryInHome(atHome) > 0.0 ? -1 : 0; k < ME_MEMORY_HOME; ++k)
    {
        const bool home = k < 0;
        const int level = home ? ME_MEMORY_HOME : k;
        const float size = meMemorySize(level);
        const float3 here = home ? atHome : p + meFrame.lightMemory.xyz, facing = home ? meMemoryTurnHome(n) : n;
        const float3 at = (here + facing * (0.25 * size)) / size - 0.5;
        const float3 first = home ? meFrame.lightMemoryHome[5].xyz : meFrame.lightMemoryCorner[level].xyz;
        if (any(at < first) || any(at > first + float(ME_MEMORY_PROBES - 1)))
            continue;
        const int3 base = int3(floor(at));
        const float3 f = at - float3(base);
        float weight[8], all = 0.0;
        for (int i = 0; i < 8; ++i)
        {
            const int3 o = int3(i & 1, (i >> 1) & 1, i >> 2);
            const float3 t = select(o == 1, f, 1.0 - f);
            const float3 to = (float3(base + o) + 0.5) * size - here;
            weight[i] = t.x * t.y * t.z * saturate(2.0 * dot(to, facing) / size + 0.2) * probeGrid[meMemoryProbeTexel(base + o, level, 1)].w;
            all += weight[i];
        }
        for (int tries = 0; tries < 3 && all > 1e-4; ++tries)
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
            if (liveClear(p, memoryPlace(cell, level)))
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
    const uint index = group.x;
    const int side = ME_MEMORY_PROBES;
    const int3 place = int3(int(index) % side, (int(index) / side) % side, (int(index) / (side * side)) % side);
    const int level = int(index) / (side * side * side);
    const bool home = level == ME_MEMORY_HOME;
    const int3 corner = int3(round(home ? meFrame.lightMemoryHome[5].xyz : meFrame.lightMemoryCorner[level].xyz));
    const int3 cell = corner + ((place - corner) & (side - 1));
    const float size = meMemorySize(level);
    if (home)  // only what something in the car or beside its walls asks for
    {
        const float3 middle = (float3(cell) + 0.5) * size, beside = 1.3 * size;
        if (size <= 0.0 || any(middle < meFrame.lightMemoryHome[3].xyz - beside) || any(middle > meFrame.lightMemoryHome[4].xyz + beside))
            return;
    }
    const int3 at = meMemoryProbeTexel(cell, level, 0), part = int3(0, 0, ME_MEMORY_PROBES * ME_MEMORY_LEVELS);
    // An eighth of the probes has its turn in a frame. One that is new has it in every frame until its cycle is whole: in half a second
    // instead of four it knows all the light it will ever find, before anyone has stopped to look at it.
    const float met = probeGrid[at + 2 * part].z;
    // Only for what shines through leaves and curtains (rays of their own find the light in front) a quarter of the probes that know their
    // light is enough. New and changed ones do not wait there either.
    // The few that ride along have it every other frame: around them everything changes, and all they show is an average over the way.
    const uint turnOf = meFrame.lightMemoryCorner[0].w > 0.5 ? 31u : home ? 1u : 7u;
    if ((index & turnOf) != (lp.table.z & turnOf))
    {
        if (met >= float(MEMORY_CYCLE))
            return;
        // Where many want turns out of their turn (a car past the lamps of a town: the light changes at all of them) they take them one
        // after another. How many do, each group finds out from 64 of them picked at random.
        const uint pick = liveHash(liveHash(index ^ (lp.table.z * 0x9E3779B9u)) + thread) % MEMORY_ALL;
        const int3 other = int3(int(pick) % side, (int(pick) / side) % side, int(pick) / (side * side) % side);
        gMemory[thread].sky = probeGrid[int3(other.xy, other.z + side * (int(pick) / (side * side * side) + ME_MEMORY_LEVELS * 2))].z < float(MEMORY_CYCLE) ? 1.0 : 0.0;
        GroupMemoryBarrierWithGroupSync();
        float share = 0.0;
        for (uint k = 0; k < MEMORY_RAYS; ++k)
            share += gMemory[k].sky / float(MEMORY_RAYS);
        const uint every = uint(ceil(share * float(MEMORY_ALL) / float(MEMORY_EXTRA)));
        if (every > 1u && probeGrid[at + 2 * part].x > 0.0 && (liveHash(index) + lp.table.z) % every != 0u)  // (one that knows nothing at all does not wait)
            return;
        GroupMemoryBarrierWithGroupSync();
    }
    memoryTurn = min(uint(max(probeGrid[at + 2 * part].w, 0.0) + 0.5), MEMORY_CYCLE - 1u);
    const uint seed = liveHash(uint(cell.x) * 73856093u ^ uint(cell.y) * 19349663u ^ uint(cell.z) * 83492791u ^ uint(level) * 977u);
    const float3 from = memoryPlace(cell, level), direction = memoryDirection(thread, seed);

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
    float3 toward = meOctDecode((float2(texel) + 0.5) / float(ME_MEMORY_OCTA));
    if (home)
        toward = meMemoryTurnBack(toward);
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
    // A lamp switched, a door opened: turn after turn finds more light than the same rays did a cycle ago, or less. The probe then has a turn
    // in every frame, as a new one, until all of its cycle has seen the light as it is now. What it shows is never anything else than what
    // its rays found. (Once the mean was thrown away: a few turns are a poor guess where one ray in hundreds brings most of the light, and a
    // wall lit up in an instant. Then the older turns were scaled by the change: compared with the next ones, they were a change again, and
    // the light of a hall pulsed for ever, once in a cycle.)
    float counted = turns + 1.0, changed = 0.0, had = min(met + 1.0, cycle);
    if (turns >= cycle && abs(light.x - ago) > 0.2 * max(light.x, ago))
        changed = light.x > ago ? max(watched, 0.0) + 1.0 : min(watched, 0.0) - 1.0;
    if (abs(changed) >= MEMORY_CHANGED && met >= cycle)
    {
        had = 0.0;
        changed = 0.0;
        counted = min(counted, 1.5 * cycle);  // (how far it sees follows faster as well)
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
        // Towards it bit by bit: the first whole cycle can lie far from what was shown, and in one step a wall would light up at once.
        const float rate = 0.2;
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
    probeGrid[at + 2 * part] = float4(min(counted, MEMORY_TURNS), changed, had, float((turn + 1u) % MEMORY_CYCLE));
}
