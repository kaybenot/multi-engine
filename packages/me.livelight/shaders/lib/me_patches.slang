// The surface cache (render/LiveLight.cpp, docs/design/surface-cache-gi.md): the light from the surroundings is kept on patches
// of the surfaces in view, a few rays per patch and frame bring it up to date, and pixels only look it up.
//
//   csPatchSweep      forgets the patches nobody asked for in a while (a part of the cache per frame)
//   csPatchAsk        what the pixels show: finds or makes the patch there and puts it on the list of this frame's work
//   csPatchArguments  how many patches csPatchUpdate has to do (indirect dispatch)
//   csPatchUpdate     new light for a patch: the sun, a lamp, and rays into its half of the sphere, lit by the patches they hit
//   csPatchGather     takes the place of ssgi.slang's csSsgiTrace: the patches around a pixel, and what is smaller than a patch
//                     from the screen; accumulation and filter are SSGI's
//
// A patch is a cell of a grid in the world, larger with the distance, one per side of a surface (LivePlace), so their number
// follows from the picture's size on the screen and not from its pixels. Patches rays hit off the screen are in the same table.
#define LIVE_PATCHES 1
#include "me_live.slang"

// ------------------------------------------------------------------------------ what a patch holds
struct PatchLight
{
    float4 y;      // harmonics L0, L1 of the luminance, nits
    float2 cocg;
    float open;    // share of the sky
};
// Two halfs in a word. GLSL's instructions: the language's own functions would ask the graphics card for 16-bit numbers.
uint patchHalfs(float2 v) { return spirv_asm { result: $$uint = OpExtInst glsl450 PackHalf2x16 $v }; }
float2 patchFloats(uint v) { return spirv_asm { result: $$float2 = OpExtInst glsl450 UnpackHalf2x16 $v }; }
PatchLight patchRead(LivePatch p)
{
    PatchLight l;
    l.y = float4(patchFloats(p.light.x), patchFloats(p.light.y)) / LIVE_SMALL;
    l.cocg = patchFloats(p.chroma) / LIVE_SMALL;
    l.open = patchFloats(p.more).x;
    return l;
}
static const float LIVE_LAMP_FRAMES = 4.0;
// Frames of the average that notices changes. A patch with few rays has to look longer: it would take rare bright rays for a lamp and
// their absence for a door that shuts, forget what it knows and flicker.
float patchShort() { return clamp(64.0 / lp.patches.x, 6.0, 16.0); }
// The light of the lamps alone, nits: three mantissas of 9 bits and an exponent. u: rounded by chance, as above.
uint patchPackLamps(float3 light, float3 u)
{
    const float most = max(max(light.r, light.g), light.b) * LIVE_SMALL;
    if (!(most > 1e-6))
        return 0;
    const int e = clamp(int(floor(log2(most))) + 1, -15, 16);
    const uint3 m = min(uint3(max(light, 0.0) * (LIVE_SMALL * exp2(float(9 - e))) + u), 511u);
    return m.r | (m.g << 9) | (m.b << 18) | (uint(e + 15) << 27);
}
float3 patchLamps(uint p) { return float3(p & 511u, (p >> 9) & 511u, (p >> 18) & 511u) * (exp2(float(p >> 27) - 24.0) / LIVE_SMALL); }
float patchFrames(LivePatch p) { return patchFloats(p.more).y; }
void patchWrite(inout LivePatch p, PatchLight l, float frames, float up)
{
    // (up: rounded up or down by chance, always down would eat the light of a long average)
    const float scale = LIVE_SMALL * (1.0 + up * (1.0 / 1024.0));
    const float4 y = l.y * scale;
    p.light = uint2(patchHalfs(y.xy), patchHalfs(y.zw));
    p.chroma = patchHalfs(l.cocg * scale);
    p.more = patchHalfs(float2(l.open, frames));
}
float3 patchRadiance(float4 y, float2 cocg, float3 d)
{
    const float l0 = max(y.x * 0.282095, 0.0), l = max(l0 + 0.488603 * dot(y.yzw, d), 0.0);
    // (the chroma is only known on average: it goes with the luminance)
    return max(meYCoCgToRgb(float3(l, cocg * (0.282095 * l / max(l0, 1e-6)))), 0.0);
}

uint patchLevel(float distance, float chance) { return min(uint(log2(max(distance / lp.cache.y, 1.0)) + chance), 15u); }

// The patch of a size at a point, for a surface at `from` (the pixel, when `at` is a point beside it): LIVE_NONE when there is
// none, or when it belongs to somebody behind a wall.
uint patchAt(float3 at, float3 from, float3 n, uint level)
{
    const int3 cell = int3(floor((at + lp.shift.xyz) / liveSize(level)));
    const uint face = liveFace(n);
    for (uint side = 0; side < LIVE_SIDES; ++side)
    {
        uint bucket;
        const uint key = liveKey(cell, level, face, side, bucket);
        const uint place = liveFind(key, bucket);
        if (place == LIVE_NONE)
            return LIVE_NONE;
        if (patchFrames(livePatches[place]) > 0.0 && liveSees(livePlaces[place], place, from, n))
            return place;
    }
    return LIVE_NONE;
}

// How bright the day is, nits: the sun on a wall that faces it and the sky's mean.
float patchDay()
{
    float3 sky = 0.0;
    for (uint i = 0; i < 6; ++i)
        sky += liveSky(float3(i / 2 == 0, i / 2 == 1, i / 2 == 2) * ((i & 1) == 0 ? 1.0 : -1.0)) / 6.0;
    return meLuminance(liveSunNits() + sky * meFrame.exposure.y);
}

// Forgets what nobody asks for, a part of the table per frame. And when the day grew darker (night falls, a cloud, another time
// of day), what every patch has kept grows darker as much: averages alone would take the light of noon through half of the night,
// from patch to patch. The lamps' share stays.
[shader("compute")]
[numthreads(64, 1, 1)]
void csPatchSweep(uint3 id : SV_DispatchThreadID)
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
        livePlaces[place].used = 0;
        livePatches[place].more = 0;
        liveKeys[place] = 0;
        return;
    }
    if (!changed || !(livePlaces[place].count > 0.0))
        return;
    const float keep = min(day, 1.0), most = day < 0.7 || day > 1.5 ? 2.0 : 1e6;
    LivePatch p = livePatches[place];
    const float3 lamps = patchLamps(p.spare.x);
    livePlaces[place].light = lamps + max(livePlaces[place].light - lamps, 0.0) * keep;
    livePlaces[place].count = min(livePlaces[place].count, most);
    PatchLight l = patchRead(p);
    l.y *= keep;
    l.cocg *= keep;
    patchWrite(p, l, min(patchFrames(p), most), 0.0);
    if (p.spare.y != LIVE_NONE)
        p.spare.y = patchHalfs(patchFloats(p.spare.y) * keep);
    livePatches[place] = p;
}

[shader("compute")]
[numthreads(1, 1, 1)]
void csPatchArguments(uint3 id : SV_DispatchThreadID)
{
    const float day = patchDay(), before = asfloat(liveArguments[4]);
    liveArguments[4] = asuint(day);
    liveArguments[5] = asuint(before > 0.0 ? max(day / before, 1e-6) : 0.0);
    // how many patches of the last update saw their light change: from one in 25 on nobody rests, for as long as it lasts and a little longer
    const float changing = min(float(liveArguments[6]) * 25.0 / max(float(liveArguments[3]), 64.0), 1.0);
    liveArguments[6] = 0;
    liveArguments[7] = asuint(max(changing > 0.2 ? changing : 0.0, asfloat(liveArguments[7]) * 0.97));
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
[numthreads(8, 8, 1)]
void csPatchAsk(uint3 id : SV_DispatchThreadID)
{
    // One low-resolution pixel out of 4 x 4, another one in every frame: a patch covers many times that.
    LiveRandom random = liveRandom(id.x | (id.y << 16), lp.table.z ^ 0x3C3C3C3Cu);
    const uint2 low = id.xy * 4 + uint2(random.next2() * 4.0);
    if (any(low >= uint2(lp.low.xy)))
        return;
    LivePixel px;
    if (!livePixel(min(int2(low) * int(lp.trace.w), int2(lp.full.xy) - 1), px))
        return;
    const bool now = lp.patches2.w > 0.5;
    const uint level = patchLevel(px.depth, random.next());
    const float size = liveSize(level);
    const float3 at = px.origin + lp.shift.xyz;
    const int3 cell = int3(floor(at / size));
    const uint face = liveFace(px.normal);
    for (uint side = 0; side < LIVE_SIDES; ++side)
    {
        uint bucket;
        bool made = false;
        const uint key = liveKey(cell, level, face, side, bucket);
        uint place = liveFind(key, bucket);
        if (place == LIVE_NONE)
            place = liveInsert(key, bucket, made);
        if (place == LIVE_NONE)
            return;  // (no room: larger patches and the ray in csPatchGather stand in)
        if (!made)
        {
            const LivePlace known = livePlaces[place];
            if (known.used == 0)
                return;  // (another pixel is making it right now)
            if (liveSees(known, place, px.origin, px.normal))
            {
                liveAsk(place, !(patchFrames(livePatches[place]) > 0.0), now);
                return;
            }
            if (side < LIVE_SIDES - 1)
                continue;
            // all are others': the last one is taken over when nobody asked for it lately
            uint before = known.used, was;
            if (lp.table.z - before < 8)
                return;
            InterlockedCompareExchange(livePlaces[place].used, before, lp.table.z, was);
            if (was != before)
                return;
        }
        LivePlace m;
        m.anchor = at;
        m.normal = livePackNormal(px.normal);
        m.light = 0.0;
        m.count = 0.0;
        m.sun = 0.0;
        m.used = lp.table.z;
        m.size = size;
        m.asked = 0;
        LivePatch p = (LivePatch)0;
        // begins with what a larger or smaller one here knows, or one beside it: with a few rays of its own it would show as a
        // stain that comes and goes while the camera moves
        const float3x3 basis = liveBasis(px.normal);
        for (uint k = 0; k < 6 && !(m.count > 0.0); ++k)
        {
            const uint other = k == 0 ? level + 1 : k == 1 ? level - 1 : level;
            if (other > 15)
                continue;
            const float3 beside = k < 2 ? 0.0 : basis[k & 1] * (k < 4 ? size : -size);
            const uint near = patchAt(px.origin + beside, px.origin, px.normal, other);
            if (near == LIVE_NONE || livePlaces[near].count < 2.0)
                continue;
            m.light = livePlaces[near].light;
            m.count = min(livePlaces[near].count, 8.0);
            p = livePatches[near];
            patchWrite(p, patchRead(p), min(patchFrames(p), 8.0), 0.0);
            p.walls = 0;
            p.spare.y = LIVE_NONE;  // (its walls are still to be found: csPatchUpdate)
            for (uint b = 0; b < LIVE_BINS / 2; ++b)
                livePatchGuide[place * (LIVE_BINS / 2) + b] = livePatchGuide[near * (LIVE_BINS / 2) + b];
        }
        livePatches[place] = p;
        livePlaces[place] = m;
        liveAsk(place, true, now);
        return;
    }
}

[shader("compute")]
[numthreads(32, 1, 1)]
void csPatchUpdate(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= liveArguments[3])
        return;
    const uint place = liveRequests[LIVE_LIST + (lp.counts.y ^ 1) * lp.counts.w + id.x];
    if (liveKeys[place] == 0)
        return;
    const LivePlace m = livePlaces[place];
    LivePatch patch = livePatches[place];
    const float known = patchFrames(patch);
    LiveRandom random = liveRandom(place, lp.table.z * 2 + 1);
    const float3 n = liveUnpackNormal(m.normal);
    const float3 anchor = m.anchor - lp.shift.xyz;
    const float3x3 basis = liveBasis(n);
    const float away = length(anchor - meFrame.cameraPos.xyz);

    // what stands around it: all of it at once for a new patch, then a direction a frame (doors move)
    const bool fresh = !(known > 0.0) || patch.spare.y == LIVE_NONE;
    for (uint w = 0; w < (fresh ? 8u : 1u); ++w)
    {
        const uint i = fresh ? w : (lp.table.z + place) & 7u;
        const LiveHit h = liveTrace(anchor + n * (0.02 * m.size), liveWallDirection(basis, i), 0.0, LIVE_FAR_WALL * m.size);
        const uint b = livePackWall(h.t < 0.0 ? -1.0 : h.t / m.size) << (8 * (i & 3u)), keep = ~(255u << (8 * (i & 3u)));
        if (i < 4)
            patch.walls.x = (patch.walls.x & keep) | b;
        else
            patch.walls.y = (patch.walls.y & keep) | b;
    }
    if (fresh)
        patch.spare.y = 0;

    // where its light came from so far
    float guide[LIVE_BINS];
    float found[LIVE_BINS];
    float total = 0.0;
    const uint pairs = LIVE_BINS / 2, first = place * pairs;
    for (uint b = 0; b < pairs; ++b)
    {
        const float2 two = known > 0.0 ? patchFloats(livePatchGuide[first + b]) : 0.0;
        guide[b * 2] = two.x;
        guide[b * 2 + 1] = two.y;
        found[b * 2] = found[b * 2 + 1] = 0.0;
        total += guide[b * 2] + guide[b * 2 + 1];
    }
    const float share = total > 0.0 ? lp.patches2.z : 0.0;
    const float least = total * (0.1 / float(LIVE_BINS));  // (every direction keeps a chance: something may have appeared there)

    const uint rays = uint(known < 1.0 ? lp.patches.y : known < 8.0 ? lp.patches.x * 2.0 : lp.patches.x);
    // Numbers that fill the square evenly (Roberts' R2 sequence) from another start in every frame. One sequence over all frames
    // would be more even still, but the guide learned from its last numbers: light came out 12 % too bright.
    const float2 from = random.next2();
    PatchLight now;
    now.y = 0.0;
    now.cocg = 0.0;
    now.open = 0.0;
    float3 light = 0.0, lamps = 0.0;
    const uint looks = max(rays / 4, 1u);
    float3 p = anchor;
    for (uint r = 0; r < rays; ++r)
    {
        if (r % 4 == 0)
        {
            // somewhere on the patch, unless a wall is on the way: shadows inside of a patch come out soft
            // (of its whole cell, wherever the anchor is: see csLiveUpdate)
            // On the surface, though: next to a pillar or a fold of cloth the cell goes on in the air, and from there a ray sees the
            // sky that the pillar never does.
            p = liveInCell(m, n, random.next2());
            const float lift = 0.08 * m.size;
            const LiveHit under = liveTrace(p + n * lift, -n, 0.0, 2.0 * lift);
            if (under.t >= 0.0)
                p += n * (lift - under.t + 0.004);
            if (under.t < 0.0 || !liveClear(anchor, p))
                p = anchor;
            lamps += liveLampLight(p, n, uint(lp.cache.w), random) / float(looks);
        }
        // directions as csLiveTrace chooses them
        float2 u = frac(from + float2(uint2(3242174889u, 2447445414u) * r) * (1.0 / 4294967296.0));
        float3 direction;
        if (u.x < share)
        {
            float at = u.x / share * total * 1.1;
            uint bin = 0;
            for (; bin < LIVE_BINS - 1 && at >= guide[bin] + least; ++bin)
                at -= guide[bin] + least;
            direction = liveInBin(bin, float2(saturate(at / (guide[bin] + least)), u.y));
        }
        else
        {
            u.x = (u.x - share) / (1.0 - share);
            const float z = max(u.x < 0.5 ? u.x * 2.0 : sqrt(u.x * 2.0 - 1.0), 1e-3);
            const float phi = 2.0 * LIVE_PI * u.y, side = sqrt(max(1.0 - z * z, 0.0));
            direction = normalize(mul(float3(side * cos(phi), side * sin(phi), z), basis));
        }
        const float cosine = dot(direction, n);
        if (cosine <= 0.0)
            continue;  // (behind the surface)
        const float matters = (1.0 + 2.0 * cosine) / (4.0 * LIVE_PI);
        float chance = matters * (1.0 - share);
        if (share > 0.0)
            chance += share * (guide[liveBin(direction)] + least) / (total * 1.1) * (float(LIVE_BINS) / (4.0 * LIVE_PI));
        const LiveHit h = liveTrace(p, direction, 0.0, lp.trace.y);
        float3 is;
        if (h.t < 0.0)
        {
            is = liveSky(direction) * meFrame.exposure.y;
            now.open += matters / chance / float(rays);
        }
        else  // (as far from the eye as the patch itself, and further with the way: what lights it from afar may be coarse)
            is = liveRadiance(liveSurface(h, p, direction, h.t * 0.5 + m.size), away + h.t, liveCoarse(h.t), true, random);
        const float bright = meLuminance(is), most = lp.history.z * meFrame.exposure.y;
        if (bright > most)
            is *= most / bright;
        found[liveBin(direction)] += min(bright * meFrame.exposure.x, lp.history.z) * (matters / chance);
        const float3 ycc = meRgbToYCoCg(is) / (chance * float(rays));
        now.y += ycc.x * float4(0.282095, 0.488603 * direction);
        now.cocg += ycc.yz * 0.282095;
        light += is * (cosine / (LIVE_PI * chance * float(rays)));
    }

    // Averaged over frames. The window grows slowly: the first frames did not know the later bounces yet
    const float up = random.next();
    float frames = known > 0.0 ? min(known + (known < 4.0 ? 1.0 : known < 16.0 ? 0.25 : 0.5), lp.cache.z) : 1.0;
    float count = m.count > 0.0 ? min(m.count + (m.count < 4.0 ? 1.0 : m.count < 16.0 ? 0.25 : 0.5), lp.cache.z) : 1.0;
    // A door opens, a lamp goes out: a short average of the light leaves the long one further behind than its noise explains.
    // The long one is then cut to about the length of the short one, and grows again.
    const float is = now.y.x * (0.282095 * LIVE_SMALL);
    const float shortly = patchShort();
    uint changes = 0;
    const float2 lately = patchFloats(patch.spare.y);  // the short average, how far a frame is off it
    if (known < 4.0 || lately.x == 0.0)
        patch.spare.y = patchHalfs(float2(is, is * 0.5));
    else
    {
        const float mean = lerp(lately.x, is, 1.0 / shortly), noise = lerp(lately.y, min(abs(is - lately.x), 1.5 * lately.y + 0.02 * lately.x), 0.5 / shortly);
        const float was = patchFloats(patch.light.x).x * 0.282095;
        // (rare bright rays look like more light: that takes a clearer difference than less light)
        if (mean - was > 0.25 * mean + 1.5 * noise || was - mean > 0.1 * was + noise)
        {
            frames = min(frames, shortly);
            ++changes;
            count = min(count, shortly);
        }
        // half way to that: it looks again in the next frame, rested or not, so that a change is not noticed late for want of looks
        else if (mean - was > 0.12 * mean + 0.75 * noise || was - mean > 0.05 * was + 0.5 * noise || abs(is - lately.x) > 3.0 * noise)
            liveAsk(place, true);
        patch.spare.y = patchHalfs(float2(mean, noise));
    }
    // A lamp that was just switched needs no guess: what it can change here at most, next to the light there is, says how much
    // of the average is out of date. (Walls are not asked: a room next door is a little less calm for half a second.)
    float news = 0.0;
    for (uint s = 0; s < 8 && lp.switched[s].w > 0.0; ++s)
    {
        const float3 to = lp.switched[s].xyz - m.anchor;
        news += lp.switched[s].w / max(dot(to, to), 0.1);
    }
    float lampFrames = min(count, LIVE_LAMP_FRAMES);
    if (news > 0.0)
    {
        ++changes;
        const float window = max(1.2 * (news + meLuminance(m.light)) / news, 2.0);
        frames = min(frames, window);
        count = min(count, window);
        lampFrames = min(lampFrames, max(window - 2.0, 1.0));
    }
    if (changes > 0)
        InterlockedAdd(liveArguments[6], 1);
    const PatchLight before = patchRead(patch);
    const float part = 1.0 / frames;
    now.y = lerp(before.y, now.y, part);
    now.cocg = lerp(before.cocg, now.cocg, part);
    now.open = lerp(before.open, now.open, part);
    patchWrite(patch, now, frames, up);
    // What lamps send straight here has little noise and is averaged over few frames: a lamp that is switched or carried around
    // reaches the walls at once, and only what bounces between them takes its time.
    const float3 lampsBefore = patchLamps(patch.spare.x), lampsNow = lerp(lampsBefore, lamps, 1.0 / lampFrames);
    patch.spare.x = patchPackLamps(lampsNow, float3(random.next2(), up));
    livePatches[place] = patch;
    const float learn = known > 0.0 ? 0.1 : 1.0;
    for (uint b = 0; b < pairs; ++b)
        livePatchGuide[first + b] = patchHalfs(lerp(float2(guide[b * 2], guide[b * 2 + 1]), float2(found[b * 2], found[b * 2 + 1]), learn));

    livePlaces[place].light = lampsNow + lerp(max(m.light - lampsBefore, 0.0), light, 1.0 / count);
    livePlaces[place].count = count;
}

// ------------------------------------------------------------------------------ pixels
// Something in the picture closer than a patch is large, along a direction: the patch does not know how it lies to this pixel.
bool patchOnScreen(LivePixel px, float3 direction, float reach, uint steps, float jitter, out float3 color)
{
    color = 0.0;
    for (uint i = 0; i < steps; ++i)
    {
        const float x = (float(i) + jitter) / float(steps);
        const float3 p = px.origin + direction * (reach * x * x);
        const float4 clip = meWorldToClip(p);
        if (clip.w <= 0.05)
            return false;
        const float2 uv = clip.xy / clip.w * 0.5 + 0.5;
        if (any(uv <= 0.0) || any(uv >= 1.0))
            return false;
        const int2 pixel = int2(uv * lp.full.xy);
        const float behind = clip.w - depthPyramid.Load(int3(pixel, 0)).r;
        if (behind < 0.002 * clip.w + 0.02 * reach || behind > 0.5 * reach)
            continue;
        const float4 facing = normalsMap.Load(int3(pixel, 0));
        if (facing.a > 0.5 && dot(normalize(facing.xyz * 2.0 - 1.0), direction) > 0.1)
            return true;  // (its back: dark)
        const float2 before = meScreenReproject(uv, motionMap.Load(int3(pixel, 0)).xy);
        if (any(before <= 0.0) || any(before >= 1.0))
            return false;
        color = colorHistory.SampleLevel(linearSampler, before, 0).rgb * lp.history.x;
        return true;
    }
    return false;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csPatchGather(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= uint2(lp.low.xy)))
        return;
    const int2 fp = min(int2(id.xy) * int(lp.trace.w), int2(lp.full.xy) - 1);
    LivePixel px;
    if (!livePixel(fp, px))
    {
        outA[id.xy] = 0;
        outB[id.xy] = float4(0, 0, 1, ME_SCREEN_SKY_DEPTH);
        return;
    }
    LiveRandom random = liveRandom(id.x | (id.y << 16), lp.table.z);
    const float3x3 basis = liveBasis(px.normal);
    const uint looks = max(uint(lp.patches.z), 1u);
    PatchLight l;
    l.y = 0.0;
    l.cocg = 0.0;
    l.open = 0.0;
    float weights = 0.0;
    for (uint k = 0; k < looks; ++k)
    {
        // a point beside the pixel, anywhere within a patch: over the pixels and frames the patches blend into each other
        const float2 u = liveSequence(id.xy, lp.table.z * looks + k, 0);
        const uint level = patchLevel(px.depth, random.next());
        const float2 offset = (u - 0.5) * 2.0 * lp.patches.w * liveSize(level);
        const uint place = patchAt(px.origin + basis[0] * offset.x + basis[1] * offset.y, px.origin, px.normal, level);
        if (place == LIVE_NONE)
            continue;
        const float3 up = liveUnpackNormal(livePlaces[place].normal);
        const float off = abs(dot(px.origin - (livePlaces[place].anchor - lp.shift.xyz), up)) / livePlaces[place].size;
        const float facing = saturate(dot(up, px.normal));
        // (one that was just made says little yet: its few rays would show as a stain when the camera moves)
        const float sure = saturate(patchFrames(livePatches[place]) / 8.0);
        const float w = (facing * facing * facing * facing * exp(-2.0 * off) + 1e-4) * (sure * sure + 1e-3);
        const PatchLight one = patchRead(livePatches[place]);
        l.y += one.y * w;
        l.cocg += one.cocg * w;
        l.open += one.open * w;
        weights += w;
    }
    for (uint k = 0; k < 3 && weights == 0.0; ++k)  // right here, and larger ones
    {
        const uint place = patchAt(px.origin, px.origin, px.normal, patchLevel(px.depth, 0.0) + k);
        if (place == LIVE_NONE)
            continue;
        l = patchRead(livePatches[place]);
        weights = 1.0;
    }
    if (weights == 0.0)
    {
        // nothing knows this spot: a ray of its own
        const float3 direction = liveCosineDirection(px.normal, random.next2());
        const LiveHit h = liveTrace(px.origin, direction, 0.0, lp.trace.y);
        float3 is;
        if (h.t < 0.0)
        {
            is = liveSky(direction) * meFrame.exposure.y;
            l.open = 1.0;
        }
        else
            is = liveRadiance(liveSurface(h, px.origin, direction, h.t * 0.5), px.depth + h.t, liveCoarse(h.t), true, random);
        const float bright = meLuminance(is), most = lp.history.z * meFrame.exposure.y;
        if (bright > most)
            is *= most / bright;
        const float3 ycc = meRgbToYCoCg(is) * (LIVE_PI / max(dot(direction, px.normal), 0.1));
        l.y = ycc.x * float4(0.282095, 0.488603 * direction);
        l.cocg = ycc.yz * 0.282095;
        weights = 1.0;
    }
    l.y *= meFrame.exposure.x / weights;
    l.cocg *= meFrame.exposure.x / weights;
    l.open /= weights;

    // What is smaller than a patch: one short way over the screen. Where something stands in it, its light takes the place of
    // what the patch says for that direction; where nothing does, the light stays as it is (and without noise).
    if (lp.patches2.x > 0.0 && lp.history.x > 0.0)
    {
        const float2 u = liveSequence(id.xy, lp.table.z, 1);
        const float z = max(u.x < 0.5 ? u.x * 2.0 : sqrt(u.x * 2.0 - 1.0), 1e-3);
        const float phi = 2.0 * LIVE_PI * u.y, side = sqrt(max(1.0 - z * z, 0.0));
        const float3 direction = normalize(mul(float3(side * cos(phi), side * sin(phi), z), basis));
        const float chance = (1.0 + 2.0 * z) / (4.0 * LIVE_PI);
        float3 near;
        if (patchOnScreen(px, direction, liveSize(patchLevel(px.depth, 0.5)), uint(lp.patches2.y), random.next(), near))
        {
            const float3 change = meRgbToYCoCg(min(near, lp.history.z) - patchRadiance(l.y, l.cocg, direction)) * (lp.patches2.x / chance);
            l.y += change.x * float4(0.282095, 0.488603 * direction);
            l.cocg += change.yz * 0.282095;
            l.open = max(l.open - lp.patches2.x * l.open, 0.0);
        }
    }
    // The difference is noisy and can take away more than there is. Light below nothing would upset the accumulation (squares brighter
    // and brighter on dark cloth), and so would more direction or color than light can have.
    l.y.x = max(l.y.x, 0.0);
    l.y.yzw *= min(1.0, 1.7320508 * l.y.x / max(length(l.y.yzw), 1e-9));
    l.cocg = clamp(l.cocg, -2.0 * l.y.x, 2.0 * l.y.x);
    outA[id.xy] = l.y;
    outB[id.xy] = float4(l.cocg, l.open, px.depth);
}

#if !LIVE_TREE
#include "me_reflect.slang"
// Live light's reflections, where the surface cache finds the rest (render/LiveLight.cpp: they share the cache of places).
[shader("compute")]
[numthreads(8, 8, 1)]
void csPatchReflect(uint3 id : SV_DispatchThreadID) { liveReflect(id); }
#endif
