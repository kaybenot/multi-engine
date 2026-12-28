// Live light (render/LiveLight.cpp, docs/design/live-light.md): what reaches a surface from its surroundings, found with
// rays through the scene every frame, on graphics cards with ray tracing units.
//
//   csLiveSweep     forgets the places nobody asked for in a while (a part of the cache per frame), and the light of a day that is over
//   csLiveArguments how many places csLiveUpdate has to do (indirect dispatch)
//   csLiveUpdate    the light at the places rays asked for in the last frame: the sun, one lamp and one more bounce, a ray each
//   csLiveTrace     takes the place of ssgi.slang's csSsgiTrace: rays from the pixels; accumulation and filter are SSGI's
//   csLiveReflect   screen-space reflections, and rays where they found nothing
//   csLiveSun       the sun's shadow of every pixel, a ray each
//
// What a ray sees is lit by the first of these that knows it (idTech 8's order: screen, world, probes):
//   1. the screen: last frame's color where the hit is on it
//   2. the cache: a hash table of places in the world, smaller near the camera. A place holds the light that reaches a
//      surface there (irradiance / pi, nits), averaged over frames, and is lit through the cache itself: every bounce
//   3. a place asked for the first time: a neighbor size's light, else rays right here with the base light (probes, sky)
//
// What they share with the surface cache is in lib/me_live.slang.
#include "me_live.slang"

[shader("compute")]
[numthreads(64, 1, 1)]
void csLiveSweep(uint3 id : SV_DispatchThreadID)
{
    const uint place = id.x;
    const float day = asfloat(liveArguments[5]);  // today's over yesterday's, 0: nothing known yet
    const bool changed = day > 0.0 && (day < 0.98 || day > 1.5);
    const bool turn = ((place - lp.counts.z) & lp.table.x) < max((lp.table.x + 1) / 32, 64u);  // (kSweepParts)
    if (!changed && !turn || place > lp.table.x || liveKeys[place] == 0)
        return;
    if (turn && lp.table.z - livePlaces[place].used > lp.table.w)
    {
        livePlaces[place].count = 0.0;
        liveKeys[place] = 0;
        return;
    }
    if (!changed || !(livePlaces[place].count > 0.0))
        return;
    // Night falls from one frame to the next: averages alone would take the light of noon through half of it, from place to place.
    // (what lamps gave goes with it for the moment and is back after two frames)
    const bool jump = day < 0.7 || day > 1.5;
    if (jump)
        livePlaces[place].light *= min(day, 1.0);
    livePlaces[place].count = min(livePlaces[place].count, jump ? 2.0 : 8.0);
}

// Frames after a sudden change of the day in which the last pictures say nothing about the light: neither what is on the screen nor
// what was accumulated.
static const uint LIVE_NEW_DAY = 30;
bool liveNewDay() { return int(liveArguments[6] - lp.table.z) > 0 && liveArguments[6] != 0; }

// The list the last frame wrote becomes the work of this one, and this frame's list starts empty.
[shader("compute")]
[numthreads(1, 1, 1)]
void csLiveArguments(uint3 id : SV_DispatchThreadID)
{
    const float day = liveDay(), before = asfloat(liveArguments[4]);
    liveArguments[4] = asuint(day);
    const float change = before > 0.0 ? max(day / before, 1e-6) : 0.0;
    liveArguments[5] = asuint(change);
    if (change > 0.0 && (change < 0.7 || change > 1.5))
        liveArguments[6] = lp.table.z + LIVE_NEW_DAY;
    const uint list = lp.counts.y;
    const uint wanted = min(liveRequests[list ^ 1], lp.counts.w);
    liveArguments[0] = (wanted + 31) / 32;
    liveArguments[1] = 1;
    liveArguments[2] = 1;
    liveArguments[3] = wanted;
    liveRequests[list] = 0;
    liveRequests[2 + list] = 0;
}

[shader("compute")]
[numthreads(32, 1, 1)]
void csLiveUpdate(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= liveArguments[3])
        return;
    const uint place = liveRequests[LIVE_LIST + (lp.counts.y ^ 1) * lp.counts.w + id.x];
    LivePlace m = livePlaces[place];
    if (liveKeys[place] == 0 || !(m.count > 0.0))
        return;
    LiveRandom random = liveRandom(place, lp.table.z * 2 + 1);
    const uint home = liveHome(m);
    const float3 facing = liveUnpackNormal(m.normal), n = liveTurnFromHome(facing, home);
    const float3 anchor = liveFromHome(m.anchor, home);
    const float away = length(anchor - meFrame.cameraPos.xyz);
    // a young place gets more rays: what it says first is what others begin with.
    const uint rays = m.count < 8.0 ? 8u : 4u;
    float3 light = 0.0;
    for (uint r = 0; r < rays; ++r)
    {
        // somewhere in the cell on the same surface, where the anchor sees it: shadows inside of a cell come out soft
        // (of the whole cell, wherever the anchor is: around the anchor, a place at the edge of a sunlit spot would depend on
        // which ray made it)
        float3 p = liveFromHome(liveInCell(m, facing, random.next2()), home);
        if (!liveClear(liveAbove(anchor, n, m.size), liveAbove(p, n, m.size)))
            p = anchor;
        light += liveLampLight(p, n, uint(lp.cache.w), random);
        const float3 direction = liveCosineDirection(n, random.next2());
        const LiveHit h = liveTrace(p, direction, 0.0, lp.trace.y);
        if (h.t < 0.0)
            light += liveSky(direction) * meFrame.exposure.y;
        else  // (as far from the eye as the place itself, and further with the way: what lights it from afar may be coarse)
            light += liveRadiance(liveSurface(h, p, direction, h.t * 0.5 + m.size), away + h.t, liveCoarse(h.t), random);
    }
    light /= float(rays);
    // a rare bright ray must not show as a flash
    const float bright = meLuminance(light), most = 16.0 * meLuminance(m.light) + meFrame.exposure.y;
    if (m.count >= 4.0 && bright > most)
        light *= most / bright;

    // the frames averaged at most: a change of the light shows within that time. Until then newer ones count more than older ones,
    // which did not know the bounces yet
    const float count = min(m.count + (m.count < 4.0 ? 1.0 : 0.25), lp.cache.z);
    livePlaces[place].light = lerp(m.light, light, 1.0 / count);
    livePlaces[place].count = count;
    if (random.next() < 1.0 / 256.0)
        livePlaces[place].asked = 0;  // (liveSees: a door that moved by does not leave the ray at every look behind)
}

// Where the light comes from, for the 64 pixels of a group together: LIVE_BINS directions around them, each as large as the
// others. A window the sun shines through is a few percent of all directions and most of the light: without this one ray in
// twenty would find it.
groupshared float liveBefore[LIVE_BINS];
groupshared uint liveFound[LIVE_BINS];

[shader("compute")]
[numthreads(8, 8, 1)]
void csLiveTrace(uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID, uint index : SV_GroupIndex)
{
    const bool newDay = liveNewDay();
    // A rare bright ray must not show as a speck. Light as bright as the day itself is none, though, however far the eye is open:
    // without that, a dark aisle lost most of the sun that bounces into it.
    const float most = max(lp.history.z, min(asfloat(liveArguments[4]) * meFrame.exposure.x, 4000.0));
    const uint groups = uint(lp.sun.z);
    const int2 middle = min(int2(group.xy * 8 + 4) * int(lp.trace.w), int2(lp.full.xy) - 1);
    float share = lp.sun.y;
    uint from = 0;
    if (share > 0.0)
    {
        const float2 before = meScreenReproject((float2(middle) + 0.5) * lp.full.zw, motionMap.Load(int3(middle, 0)).xy);
        const uint2 tile = uint2(clamp(int2(before * lp.low.xy) / 8, int2(0, 0), (int2(lp.low.xy) + 7) / 8 - 1));
        from = (tile.y * groups + tile.x) * LIVE_BINS;
    }
    liveBefore[index] = share > 0.0 ? liveGuideBefore[from + index] : 0.0;
    liveFound[index] = 0;
    GroupMemoryBarrierWithGroupSync();
    float total = 0.0;
    for (uint k = 0; k < LIVE_BINS; ++k)
        total += liveBefore[k];
    if (!(total > 0.0))
        share = 0.0;
    const float least = total * (0.1 / float(LIVE_BINS));  // (every direction keeps a chance: something may have appeared there)

    const int2 fp = min(int2(id.xy) * int(lp.trace.w), int2(lp.full.xy) - 1);
    LivePixel px;
    if (all(id.xy < uint2(lp.low.xy)))
    {
        if (livePixel(fp, px))
        {
            LiveRandom random = liveRandom(id.x | (id.y << 16), lp.table.z);
            const float3x3 basis = liveBasis(px.normal);
            const uint rays = lp.trace.x > 1.0 && liveAppeared(fp, px.depth) ? uint(lp.trace.x) : 1u;
            float4 sh = 0.0;
            float2 cocg = 0.0;
            float open = 0.0;  // the share of the sky: what it shows of itself in reflections
            bool moving = false;
            const uint home = livePixelHome(fp, px.position);
            for (uint r = 0; r < rays; ++r)
            {
                // Directions by how much they matter for the light on the surface in harmonics L0 + L1, (1 + 2 cos) / 4 pi (half of
                // them even over the hemisphere, half by the cosine), or by where the light came from. Counted by the chance of
                // both together, so neither can be wrong about the light, only slower to find it.
                float2 u = liveSequence(id.xy, lp.table.z, r);
                float3 direction;
                if (u.x < share)
                {
                    float at = u.x / share * total * 1.1;
                    uint bin = 0;
                    for (; bin < LIVE_BINS - 1 && at >= liveBefore[bin] + least; ++bin)
                        at -= liveBefore[bin] + least;
                    direction = liveInBin(bin, float2(saturate(at / (liveBefore[bin] + least)), u.y));
                }
                else
                {
                    u.x = (u.x - share) / (1.0 - share);
                    const float z = max(u.x < 0.5 ? u.x * 2.0 : sqrt(u.x * 2.0 - 1.0), 1e-3);
                    const float phi = 2.0 * LIVE_PI * u.y, side = sqrt(max(1.0 - z * z, 0.0));
                    direction = normalize(mul(float3(side * cos(phi), side * sin(phi), z), basis));
                }
                const float cosine = dot(direction, px.normal);
                if (cosine <= 0.0)
                    continue;  // (behind the surface: another pixel's light)
                const float matters = (1.0 + 2.0 * cosine) / (4.0 * LIVE_PI);
                float chance = matters * (1.0 - share);
                if (share > 0.0)
                    chance += share * (liveBefore[liveBin(direction)] + least) / (total * 1.1) * (float(LIVE_BINS) / (4.0 * LIVE_PI));
                const LiveHit h = liveTrace(px.origin, direction, 0.0, lp.trace.y);
                float3 light;
                if (h.t < 0.0)
                {
                    light = liveSky(direction);
                    open += matters / chance;
                }
                else
                {
                    const float cone = h.t * 0.25;
                    const LiveSurface s = liveSurface(h, px.origin, direction, cone);
                    if (s.back)
                        light = 0.0;
                    else if (newDay || !liveOnScreen(s, cone, light))
                        light = liveRadiance(s, px.depth + h.t, liveCoarse(h.t), random) * meFrame.exposure.x;
                    moving = moving || (s.moves && s.home != home && h.t < lp.trace.z);  // (what moves along does not)
                }
                const float bright = meLuminance(light);
                if (bright > most)
                    light *= most / bright;
                InterlockedAdd(liveFound[liveBin(direction)], uint(min(bright, most) * (matters / chance) * 4096.0));
                const float3 ycc = meRgbToYCoCg(light) / (chance * float(rays));
                sh += ycc.x * float4(0.282095, 0.488603 * direction);
                cocg += ycc.yz * 0.282095;
            }
            outA[id.xy] = sh;
            outB[id.xy] = float4(cocg, open / float(rays), moving || newDay ? -px.depth : px.depth);  // (as csSsgiTrace: negative = saw a moving object: a short history)
        }
        else
        {
            outA[id.xy] = 0;
            outB[id.xy] = float4(0, 0, 1, ME_SCREEN_SKY_DEPTH);
        }
    }
    GroupMemoryBarrierWithGroupSync();
    const float found = float(liveFound[index]) / 4096.0;
    liveGuide[(group.y * groups + group.x) * LIVE_BINS + index] = share > 0.0 ? lerp(liveBefore[index], found, 0.1) : found;
}

#include "me_reflect.slang"
[shader("compute")]
[numthreads(8, 8, 1)]
void csLiveReflect(uint3 id : SV_DispatchThreadID) { liveReflect(id); }

// ------------------------------------------------------------------------------ the sun's shadows
[shader("compute")]
[numthreads(8, 8, 1)]
void csLiveSun(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= uint2(lp.full.xy)))
        return;
    LivePixel px;
    float lit = 1.0;
    if (livePixel(int2(id.xy), px) && dot(px.normal, meMainLightDirection()) > 0.0)
        lit = liveOpen(px.origin, liveInCone(meMainLightDirection(), lp.sun.x, liveSequence(id.xy, lp.table.z, 0)), lp.trace.y * 4.0);
    outShadow[id.xy] = float4(lit, lit, lit, 1.0);
}
