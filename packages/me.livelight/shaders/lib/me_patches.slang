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
// (never infinite nor not a number: the filter and the bounces of light would carry a single one to every patch, for good. The bits are
// asked, because a compiler may take it for granted that there are none.)
uint patchHalfs(float2 v)
{
    const bool2 broken = (asuint(v) & 0x7F800000u) == 0x7F800000u;
    const float2 kept = clamp(select(broken, float2(0.0), v), -65504.0, 65504.0);
    return spirv_asm { result: $$uint = OpExtInst glsl450 PackHalf2x16 $kept };
}
float2 patchFloats(uint v) { return spirv_asm { result: $$float2 = OpExtInst glsl450 UnpackHalf2x16 $v }; }
PatchLight patchRead(LivePatch p)
{
    PatchLight l;
    l.y = float4(patchFloats(p.light.x), patchFloats(p.light.y)) / LIVE_SMALL;
    l.cocg = patchFloats(p.chroma) / LIVE_SMALL;
    l.open = patchFloats(p.more).x;
    return l;
}
static const uint LIVE_LOST = 1, LIVE_MOVED = 2, LIVE_NOWHERE = 3;  // LivePlace::kind: whether its spot is on a surface that rays meet
static const uint LIVE_LOOK = 4;  // rays from one point of a patch
static const uint LIVE_WORK = 4;  // livePatchWork: [0] looks this frame, [1] wanted, [2] wanted last frame; then for each request its first
                                  // look and how many << 26, then for each look its patch and its number << 26, then for each look the
                                  // normal of the surface that rays meet at the patch's spot (in its home, all ones: there is none) and
                                  // the light of the lamps there (patchPackLamps)
uint patchLookAt(uint look) { return LIVE_WORK + lp.counts.w + uint(lp.patches.w) + look * 2; }
struct PatchRay  // where a ray goes (csPatchStart), then what it found (csPatchShoot)
{
    float4 y;      // before: the direction, and by what chance it was chosen
    float2 cocg;   // before: x = the cosine to the patch's normal, y = how far the patch is from the eye
    float open;
    float sent;    // the light, for the eye as open as it is, squared
    float3 light;  // irradiance / pi; before: where it starts
    uint bin;      // its direction's + 1, 0: no ray
};
[[vk::binding(21, 1)]] RWStructuredBuffer<uint> livePatchWork;
[[vk::binding(22, 1)]] RWStructuredBuffer<PatchRay> livePatchRays;
static const float LIVE_LAMP_FRAMES = 4.0;
// What csPatchUpdate and csPatchFilter look at around a patch is shared among so many threads. One alone reads or traces it one after the
// other, and all of the graphics card waited for the slowest: a third of the patches took as long.
static const uint PATCH_THREADS = 8;
static const int LIVE_AROUND = 2;             // patches to either side csPatchFilter looks at
static const float LIVE_GUIDE = 0.98;  // how much of what a direction sent is still known after a ray that way
static const float LIVE_WIDE = 32.0;  // the light of rare bright rays goes from patch to patch about as many times
static const float LIVE_RARE_FRAMES = 512.0;  // what rare bright rays bring is averaged over so many updates
static const float LIVE_RAREST = 256.0;  // and one update of a patch that knows its light brings at most so many times that,
static const float LIVE_RARE_COLOR = 64.0;  // so many times that in its own color, and the rest in the color of the light known there
static const float LIVE_TOLD = 12.0;  // a new patch that begins with another's light takes it for so many updates of its own
static const float LIVE_FAINT = 0.002;  // light on a surface that the eye, as open as it is now, just sees
static const float LIVE_LONG = 4.0;  // a patch whose light stays averages so many times what it needs to rest
static const float LIVE_SHOWN_FRAMES = 6.0;   // what pixels see follows over so many updates
// Frames of the average that notices changes. A patch with few rays has to look longer: it would take rare bright rays for a lamp and
// their absence for a door that shuts, forget what it knows and flicker.
float patchShort() { return clamp(96.0 / lp.patches.x, 8.0, 16.0); }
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
// What pixels see of it.
PatchLight patchShown(LivePatch p)
{
    if (p.shownMore == 0)
        return patchRead(p);
    PatchLight l;
    l.y = float4(patchFloats(p.shown.x), patchFloats(p.shown.y)) / LIVE_SMALL;
    l.cocg = patchFloats(p.shownChroma) / LIVE_SMALL;
    l.open = patchFloats(p.shownMore).x;
    return l;
}
PatchLight patchUnpack(uint2 y, uint cocg)
{
    PatchLight l;
    l.y = float4(patchFloats(y.x), patchFloats(y.y)) / LIVE_SMALL;
    l.cocg = patchFloats(cocg) / LIVE_SMALL;
    l.open = 0.0;
    return l;
}
void patchPack(PatchLight l, float up, out uint2 y, out uint cocg)
{
    const float scale = LIVE_SMALL * (1.0 + up * (1.0 / 1024.0));
    y = uint2(patchHalfs(l.y.xy * scale), patchHalfs(l.y.zw * scale));
    cocg = patchHalfs(l.cocg * scale);
}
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

// How much the next larger patches count already, size: log2 of the distance over the one up to which the smallest are used.
float patchLarger(float size) { return smoothstep(0.6, 1.0, frac(size)); }
uint patchLevel(float distance, float chance)
{
    const float size = log2(max(distance / lp.cache.y, 1.0));
    return min(uint(size) + (chance < patchLarger(size) ? 1u : 0u), 15u);
}

// The patch of a size at a point of a home, for a surface at `from` with the normal n in render space (the pixel, when `at` is a point
// beside it): LIVE_NONE when there is none, or when it belongs to somebody behind a wall.
uint patchAt(float3 at, float3 from, float3 n, uint level, uint home)
{
    const int3 cell = int3(floor(at / liveSize(level)));
    const uint face = liveFace(liveTurnToHome(n, home));
    for (uint side = 0; side < LIVE_SIDES; ++side)
    {
        uint bucket;
        const uint key = liveKey(cell, level, face, side, home, bucket);
        const uint place = liveFind(key, bucket);
        if (place == LIVE_NONE)
            return LIVE_NONE;
        if (patchFrames(livePatches[place]) > 0.0 && liveSees(livePlaces[place], place, from, n))
            return place;
    }
    return LIVE_NONE;
}

// Forgets what nobody asks for, a part of the table per frame. And when the day grew darker (night falls, a cloud, another time
// of day), what every patch has kept grows darker as much: averages alone would take the light of noon through half of the night,
// from patch to patch. The lamps' share stays.
bool patchNewDay(float day) { return day > 0.0 && (day < 0.98 || day > 1.5); }
uint patchSweepPart() { return max((lp.table.x + 1) / 32, 64u); }  // (kSweepParts)

[shader("compute")]
[numthreads(64, 1, 1)]
void csPatchSweep(uint3 id : SV_DispatchThreadID)
{
    const float day = asfloat(liveArguments[5]);  // today's over yesterday's, 0: nothing known yet
    const bool changed = patchNewDay(day);
    const uint place = changed ? id.x : (id.x + lp.counts.z) & lp.table.x;  // (csPatchArguments: all of the table, or the part whose turn it is)
    const bool turn = ((place - lp.counts.z) & lp.table.x) < patchSweepPart();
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
    p.shownMore = 0;
    l = patchUnpack(p.rare, p.rareChroma);
    l.y *= keep;
    l.cocg *= keep;
    patchPack(l, 0.0, p.rare, p.rareChroma);
    l = patchUnpack(p.wide, p.wideChroma);
    l.y *= keep;
    l.cocg *= keep;
    patchPack(l, 0.0, p.wide, p.wideChroma);
    livePatches[place] = p;
}

[shader("compute")]
[numthreads(1, 1, 1)]
void csPatchArguments(uint3 id : SV_DispatchThreadID)
{
    const float day = liveDay(), before = asfloat(liveArguments[4]);
    liveArguments[4] = asuint(day);
    const float news = before > 0.0 ? max(day / before, 1e-6) : 0.0;
    liveArguments[5] = asuint(news);
    liveArguments[9] = (patchNewDay(news) ? lp.table.x + 1 : patchSweepPart()) / 64;  // (the next frame's csPatchSweep)
    liveArguments[10] = 1;
    liveArguments[11] = 1;
    // How many patches of the last update saw their light change: from one in 14 on nobody rests, for as long as it lasts and a little
    // longer. One in 30 takes noise for a change at any time. Only those count that knew their light: a camera that moves makes new
    // ones all the time, and they change while they learn.
    const float changing = saturate(float(liveArguments[6]) * 25.0 / max(float(liveArguments[8]), 64.0) - 0.75);
    liveArguments[6] = 0;
    liveArguments[8] = 0;
    liveArguments[7] = asuint(max(changing > 0.2 ? changing : 0.0, asfloat(liveArguments[7]) * 0.97));
    const uint list = lp.counts.y;
    const uint wanted = min(liveRequests[list ^ 1], lp.counts.w);
    liveArguments[0] = (wanted + 31) / 32;
    liveArguments[1] = 1;
    liveArguments[2] = 1;
    liveArguments[3] = wanted;
    liveRequests[list] = 0;
    liveRequests[2 + list] = 0;
    liveArguments[12] = 0;  // (csPatchPlan)
    liveArguments[13] = 1;
    liveArguments[14] = 1;
    liveArguments[16] = 0;
    liveArguments[17] = 1;
    liveArguments[18] = 1;
    liveArguments[20] = (wanted + 64 / PATCH_THREADS - 1) / (64 / PATCH_THREADS);  // (csPatchUpdate, csPatchFilter)
    liveArguments[21] = 1;
    liveArguments[22] = 1;
    livePatchWork[2] = livePatchWork[1];
    livePatchWork[0] = 0;
    livePatchWork[1] = 0;
}

// What the pixels of a group ask for: hundreds in a row want the same patch, and looking for it is most of the work.
struct AskedHere
{
    int3 cell;
    uint what;  // level, face and home, all ones: nothing
    float3 at;
};
groupshared AskedHere askedHere[64];

// Whether the pixel at a step from this one asks for the same patch from the same surface.
bool patchAsksToo(uint2 local, int2 step, AskedHere mine, float near)
{
    const int2 other = int2(local) + step;
    if (any(other < 0))
        return false;
    const AskedHere its = askedHere[other.y * 8 + other.x];
    return its.what == mine.what && all(its.cell == mine.cell) && distance(its.at, mine.at) < near;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void csPatchAsk(uint3 thread : SV_DispatchThreadID, uint3 local : SV_GroupThreadID)
{
    // (Every pixel, or one of four on the lowest quality: with one out of 16, what a moving camera uncovers had no patches in time and
    // showed up to twice too bright.)
    const uint every = uint(lp.sun.w);
    const uint3 id = uint3(thread.xy * every + uint2(lp.table.z & 1u, (lp.table.z >> 1) & 1u) * (every - 1u), 0);
    AskedHere mine;
    mine.cell = 0;
    mine.what = LIVE_NONE;
    mine.at = 0.0;
    LivePixel px = {};
    LiveRandom random = liveRandom(id.x | (id.y << 16), lp.table.z ^ 0x3C3C3C3Cu);
    uint level = 0, face = 0, home = 0;
    float size = 0.0;
    if (all(id.xy < uint2(lp.low.xy)) && livePixel(min(int2(id.xy) * int(lp.trace.w), int2(lp.full.xy) - 1), px))
    {
        level = patchLevel(px.depth, random.next());
        size = liveSize(level);
        home = livePixelHome(min(int2(id.xy) * int(lp.trace.w), int2(lp.full.xy) - 1), px.position);
        face = liveFace(liveTurnToHome(px.normal, home));
        mine.at = liveToHome(px.origin, home);
        mine.cell = int3(floor(mine.at / size));
        mine.what = (home * 16 + level) * 8 + face;
    }
    askedHere[local.y * 8 + local.x] = mine;
    GroupMemoryBarrierWithGroupSync();
    if (mine.what == LIVE_NONE)
        return;
    const float near = 0.25 * size;
    if (patchAsksToo(local.xy, int2(-1, 0), mine, near) || patchAsksToo(local.xy, int2(0, -1), mine, near) || patchAsksToo(local.xy, int2(-1, -1), mine, near) ||
        patchAsksToo(local.xy, int2(-2, 0), mine, near) || patchAsksToo(local.xy, int2(0, -2), mine, near))
        return;
    const bool now = lp.patches2.w > 0.5;
    const float3 at = mine.at, facing = liveTurnToHome(px.normal, home);
    const int3 cell = mine.cell;
    for (uint side = 0; side < LIVE_SIDES; ++side)
    {
        uint bucket;
        bool made = false;
        const uint key = liveKey(cell, level, face, side, home, bucket);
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
                // (its spot has no surface any more, or never had one: this one here will do. Once: small things are in no ray scene)
                if ((known.kind & 255u) == LIVE_LOST && random.next() < 1.0 / 4.0)
                {
                    livePlaces[place].anchor = at;
                    livePlaces[place].normal = livePackNormal(facing);
                    livePlaces[place].kind = LIVE_MOVED | (home << 8);
                }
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
        m.normal = livePackNormal(facing);
        m.light = 0.0;
        m.count = 0.0;
        m.kind = home << 8;
        m.used = lp.table.z;
        m.size = size;
        m.asked = 0;
        LivePatch p = (LivePatch)0;
        // begins with what a larger or smaller one here knows, or one beside it: with a few rays of its own it would show as a
        // stain that comes and goes while the camera moves
        const float3x3 basis = liveBasis(facing);
        for (uint k = 0; k < (liveYoungHome(home) ? 9u : 8u) && !(m.count > 0.0); ++k)
        {
            const uint other = k == 0 ? level + 1 : k == 1 ? level - 1 : k < 6 || k == 8 ? level : level + k - 4;
            if (other > 15)
                continue;
            const float3 beside = k < 2 || k > 5 ? 0.0 : basis[k & 1] * (k < 4 ? size : -size);
            const uint near = k < 8 ? patchAt(at + beside, px.origin, px.normal, other, home) : liveBeforeHome(at, facing, level);
            if (near == LIVE_NONE || livePlaces[near].count < 2.0)
                continue;
            // (not the light of the room next door: larger ones reach further than a wall is thick, and one that was made just now does not
            // know its walls yet)
            if (k < 8 && !liveClear(px.origin + px.normal * (0.1 * size), liveFromHome(livePlaces[near].anchor + liveUnpackNormal(livePlaces[near].normal) * (0.1 * size), home)))
                continue;
            m.light = livePlaces[near].light;
            m.count = min(livePlaces[near].count, LIVE_TOLD);
            p = livePatches[near];
            patchWrite(p, patchRead(p), min(patchFrames(p), LIVE_TOLD), 0.0);
            p.walls = 0;
            p.rareFrames = asuint(min(asfloat(p.rareFrames), LIVE_TOLD));  // (or a mistake here would stay for 500 updates)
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

// How many looks a patch gets. More rays for a patch that is new, or its first frames stay as a stain for a while, and for a large one,
// which many rays ask. When all together want more than there is time for, each gets less: a new hall, where every patch is new, fills
// evenly.
float patchWants(float known, float size)
{
    const float more = known < 16.0 ? 6.0 : size > 3.9 * lp.cache.x ? 2.0 : 1.0;
    return clamp((known < 1.0 ? lp.patches.y : lp.patches.x * more) / float(LIVE_LOOK), 1.0, 63.0);
}
uint patchLooks(float known, float size)
{
    return uint(max(patchWants(known, size) * min(lp.patches.z / max(float(livePatchWork[2]), 1.0), 1.0), 1.0));
}

// What patches need of rays this frame, four at a time ("looks"): each look is a thread of csPatchStart, which finds where they start,
// and four of csPatchShoot. The graphics card waits for the longest thread: as long as one did all of a look, one ray after the other,
// half as many patches took no less time.
[shader("compute")]
[numthreads(32, 1, 1)]
void csPatchPlan(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= liveArguments[3])
        return;
    livePatchWork[LIVE_WORK + id.x] = 0;
    const uint place = liveRequests[LIVE_LIST + (lp.counts.y ^ 1) * lp.counts.w + id.x];
    if (liveKeys[place] == 0)
        return;
    const float known = patchFrames(livePatches[place]);
    const float size = livePlaces[place].size;
    const uint looks = patchLooks(known, size);
    uint at;
    InterlockedAdd(livePatchWork[1], uint(patchWants(known, size)));
    InterlockedAdd(livePatchWork[0], looks, at);
    const uint most = uint(lp.patches.w);
    const bool fits = at + looks <= most;
    for (uint i = 0; i < looks && at + i < most; ++i)
        livePatchWork[LIVE_WORK + lp.counts.w + at + i] = fits ? place | (i << 26) : LIVE_NONE;
    if (at < most)
    {
        InterlockedMax(liveArguments[12], (min(at + looks, most) + 63) / 64);
        InterlockedMax(liveArguments[16], (min(at + looks, most) * LIVE_LOOK + 63) / 64);
    }
    if (fits)
        livePatchWork[LIVE_WORK + id.x] = at | (looks << 26);
}

[shader("compute")]
[numthreads(64, 1, 1)]
void csPatchStart(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= min(livePatchWork[0], uint(lp.patches.w)))
        return;
    const uint job = livePatchWork[LIVE_WORK + lp.counts.w + id.x];
    if (job == LIVE_NONE)
        return;
    const uint place = job & 0x3FFFFFFu, look = job >> 26;
    const LivePlace m = livePlaces[place];
    const LivePatch patch = livePatches[place];
    const float known = patchFrames(patch);
    const uint looks = patchLooks(known, m.size), rays = looks * LIVE_LOOK;
    LiveRandom random = liveRandom(place ^ (look * 0x9E3779B9u), lp.table.z * 2 + 0x40000001u);
    const uint home = liveHome(m);
    const float3 facing = liveUnpackNormal(m.normal), n = liveTurnFromHome(facing, home);  // (the light's directions are the world's)
    const float3 anchor = liveFromHome(m.anchor, home);
    const float3x3 basis = liveBasis(n);
    const float away = length(anchor - meFrame.cameraPos.xyz);

    // where its light came from so far
    float guide[LIVE_BINS];
    float total = 0.0;
    const uint pairs = LIVE_BINS / 2, first = place * pairs;
    for (uint b = 0; b < pairs; ++b)
    {
        const float2 two = known > 0.0 ? patchFloats(livePatchGuide[first + b]) : 0.0;
        guide[b * 2] = two.x;
        guide[b * 2 + 1] = two.y;
        total += guide[b * 2] + guide[b * 2 + 1];
    }
    const float share = total > 0.0 ? lp.patches2.z : 0.0;
    const float least = total * (0.1 / float(LIVE_BINS));  // (every direction keeps a chance: something may have appeared there)

    // Numbers that fill the square evenly (Roberts' R2 sequence) from another start in every frame. One sequence over all frames
    // would be more even still, but the guide learned from its last numbers: light came out 12 % too bright.
    LiveRandom start = liveRandom(place, lp.table.z * 2 + 1);
    const float2 from = start.next2();
    // The spot the patch was made for, as the rays' scene has it: a pixel's place comes from the depth of a cloth that sways or is drawn
    // from another copy, and from a hair's breadth behind it every ray ends at once. Such a patch stayed black for good.
    float3 sure = anchor;
    const float reach = 0.15 * m.size;
    // (The nearest surface along the normal, looked for from the spot itself. From above, another fold could be in the way: then the patch
    // stood on that one's other side, in the sun, and showed its light.)
    // The way down begins a hair above it: a ray from the surface itself misses that surface now and then, and found the other side of a
    // thin wall. A dark room was lit by the lamp of the one next door.
    const float hair = 0.005 * m.size;
    LiveHit back = liveTrace(anchor + n * hair, -n, 0.0, reach + hair);
    float down = back.t - hair;
    if (back.t < 0.0 || down > hair)
    {
        const LiveHit over = liveTrace(anchor, n, 0.0, back.t >= 0.0 ? min(down, 0.25 * reach) : 0.25 * reach);
        if (over.t >= 0.0)
        {
            back = over;
            down = -over.t;
        }
    }
    if (back.t >= 0.0)
        sure += n * (0.004 - down);
    // A pixel's normal has the threads of a woven cloth in it. Rays that leave along it into the cloth's own surface find nothing but
    // darkness, and whole folds showed black blots.
    const float3 flat = back.t >= 0.0 ? liveHitFace(back, -n) : n;  // (on the normal's side, wherever the ray came from)
    float3 p = sure;
    // somewhere on the patch, unless a wall is on the way: shadows inside of a patch come out soft
    // (of its whole cell, wherever the anchor is: see csLiveUpdate)
    // On the surface, though: next to a pillar or a fold of cloth the cell goes on in the air, and from there a ray sees the
    // sky that the pillar never does.
    p = liveFromHome(liveInCell(m, facing, random.next2()), home);
    const float lift = 0.08 * m.size;
    const LiveHit under = liveTrace(p + n * lift, -n, 0.0, 2.0 * lift);
    if (under.t >= 0.0)
        p += n * (lift - under.t + 0.004);
    // (the same thing, lying the same way: beside a narrow curtain another one hangs in the sun, and its light came through as black holes)
    const bool same = under.t >= 0.0 && (back.t < 0.0 || (under.instance == back.instance && dot(liveHitFace(under, -n), flat) > 0.5));
    if (!same || !liveClear(sure, p))
        p = sure;
    livePatchWork[patchLookAt(id.x)] = back.t >= 0.0 ? livePackNormal(liveTurnToHome(flat, home)) : LIVE_NONE;
    livePatchWork[patchLookAt(id.x) + 1] = patchPackLamps(liveLampLight(p, n, uint(lp.cache.w), random) / float(looks), float3(random.next2(), random.next()));
    PatchRay f;
    f.open = 0.0;
    f.sent = 0.0;
    f.light = p;
    for (uint ray = 0; ray < LIVE_LOOK; ++ray)
    {
        const uint r = look * LIVE_LOOK + ray;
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
        const float cosine = dot(direction, n), matters = (1.0 + 2.0 * cosine) / (4.0 * LIVE_PI);
        float chance = matters * (1.0 - share);
        if (share > 0.0)
            chance += share * (guide[liveBin(direction)] + least) / (total * 1.1) * (float(LIVE_BINS) / (4.0 * LIVE_PI));
        direction -= flat * (2.0 * min(dot(direction, flat), 0.0));
        f.y = float4(direction, chance * float(rays));
        f.cocg = float2(cosine, away);
        f.bin = cosine > 0.0 ? liveBin(direction) + 1 : 0;  // (else behind the surface)
        livePatchRays[id.x * LIVE_LOOK + ray] = f;
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void csPatchShoot(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= min(livePatchWork[0], uint(lp.patches.w)) * LIVE_LOOK)
        return;
    const uint job = livePatchWork[LIVE_WORK + lp.counts.w + id.x / LIVE_LOOK];
    if (job == LIVE_NONE)
        return;
    PatchRay f = livePatchRays[id.x];
    if (f.bin == 0)
        return;
    const uint place = job & 0x3FFFFFFu;
    LiveRandom random = liveRandom(place ^ (((job >> 26) * LIVE_LOOK + id.x % LIVE_LOOK) * 0x9E3779B9u), lp.table.z * 2 + 0x80000001u);
    const float3 p = f.light, direction = f.y.xyz;
    const float share = 1.0 / f.y.w, cosine = f.cocg.x, away = f.cocg.y;
    const LiveHit h = liveTrace(p, direction, 0.0, lp.trace.y);
    float3 is;
    if (h.t < 0.0)
    {
        is = liveSky(direction) * meFrame.exposure.y;
        f.open = (1.0 + 2.0 * cosine) / (4.0 * LIVE_PI) * share;
    }
    else  // (as far from the eye as the patch itself, and further with the way: what lights it from afar may be coarse)
        is = liveRadiance(liveSurface(h, p, direction, h.t * 0.5 + livePlaces[place].size), away + h.t, liveCoarse(h.t), random);
    // (a surface in the sun is never too bright: with a limit that follows the eye alone, a dark hall lost its light as the eye opened)
    const float bright = meLuminance(is), most = max(lp.history.z * meFrame.exposure.y, asfloat(liveArguments[4]));
    if (bright > most)
        is *= most / bright;
    const float sent = min(bright, most) * meFrame.exposure.x * (1.0 + 2.0 * cosine);
    f.sent = sent * sent;
    const float3 ycc = meRgbToYCoCg(is) * share;
    f.y = ycc.x * float4(0.282095, 0.488603 * direction);
    f.cocg = ycc.yz * 0.282095;
    f.light = is * (cosine / LIVE_PI * share);
    livePatchRays[id.x] = f;
}

// It lies as the surface does, as far as it still belongs to its side of the cell. face: the surface's normal, LIVE_NONE: there is none.
float3 patchLies(LivePlace m, uint face)
{
    const float3 n = liveUnpackNormal(m.normal);
    if (face == LIVE_NONE)
        return n;
    const float3 flat = liveUnpackNormal(face);
    for (float part = 1.0; part > 0.2; part -= 0.25)
    {
        const float3 between = normalize(lerp(n, flat, part));
        if (liveFace(between) == liveFace(n))
            return between;
    }
    return n;
}

groupshared uint patchWalls[64];

[shader("compute")]
[numthreads(64, 1, 1)]
void csPatchUpdate(uint3 id : SV_DispatchThreadID, uint index : SV_GroupIndex)
{
    // what stands around it: all of it at once for a new patch, then a direction a frame (doors move)
    const uint item = id.x / PATCH_THREADS, thread = id.x % PATCH_THREADS;
    uint place = LIVE_NONE, work = 0;
    float3 n = 0.0;  // (in its home)
    patchWalls[index] = LIVE_NONE;
    if (item < liveArguments[3])
    {
        place = liveRequests[LIVE_LIST + (lp.counts.y ^ 1) * lp.counts.w + item];
        work = liveKeys[place] != 0 ? livePatchWork[LIVE_WORK + item] : 0;
    }
    if (work != 0)
    {
        const LivePlace its = livePlaces[place];
        n = patchLies(its, livePatchWork[patchLookAt(work & 0x3FFFFFFu)]);
        if (!(patchFrames(livePatches[place]) > 0.0) || livePatches[place].spare.y == LIVE_NONE || thread == ((lp.table.z + place) & 7u))
        {
            const uint home = liveHome(its);
            const float3 from = liveFromHome(its.anchor, home) + liveTurnFromHome(n, home) * (0.02 * its.size);
            const LiveHit h = liveTrace(from, liveTurnFromHome(liveWallDirection(liveBasis(n), thread), home), 0.0, LIVE_FAR_WALL * its.size);
            patchWalls[index] = livePackWall(h.t < 0.0 ? -1.0 : h.t / its.size);
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (work == 0 || thread != 0)
        return;
    const LivePlace m = livePlaces[place];
    LivePatch patch = livePatches[place];
    float known = patchFrames(patch);
    LiveRandom random = liveRandom(place, lp.table.z * 2 + 1);
    const uint face = livePatchWork[patchLookAt(work & 0x3FFFFFFu)];
    const bool there = face != LIVE_NONE;
    const uint home = liveHome(m);
    uint state = m.kind & 255u;
    if (there)
    {
        if (state == LIVE_MOVED)  // what it gathered at its old spot is worth little
            known = min(known, 4.0);
        state = 0;
    }
    else
        state = state == 0 ? LIVE_LOST : state == LIVE_MOVED ? LIVE_NOWHERE : state;
    const float3 anchor = liveFromHome(m.anchor, home), up = liveTurnFromHome(n, home);

    for (uint i = 0; i < 8; ++i)
    {
        const uint wall = patchWalls[index + i];
        if (wall == LIVE_NONE)
            continue;
        const uint b = wall << (8 * (i & 3u)), keep = ~(255u << (8 * (i & 3u)));
        if (i < 4)
            patch.walls.x = (patch.walls.x & keep) | b;
        else
            patch.walls.y = (patch.walls.y & keep) | b;
    }
    if (!(patchFrames(patch) > 0.0) || patch.spare.y == LIVE_NONE)
        patch.spare.y = 0;

    // where its light came from so far
    float guide[LIVE_BINS];
    float found[LIVE_BINS];
    float tried[LIVE_BINS];
    float total = 0.0;
    const uint pairs = LIVE_BINS / 2, first = place * pairs;
    for (uint b = 0; b < pairs; ++b)
    {
        const float2 two = known > 0.0 ? patchFloats(livePatchGuide[first + b]) : 0.0;
        guide[b * 2] = two.x;
        guide[b * 2 + 1] = two.y;
        found[b * 2] = found[b * 2 + 1] = 0.0;
        tried[b * 2] = tried[b * 2 + 1] = 0.0;
        total += guide[b * 2] + guide[b * 2 + 1];
    }

    PatchLight now;
    now.y = 0.0;
    now.cocg = 0.0;
    now.open = 0.0;
    float3 light = 0.0, lamps = 0.0;
    float top = 0.0;  // the brightest ray's share
    for (uint k = 0; k < (work >> 26); ++k)
    {
        const uint look = (work & 0x3FFFFFFu) + k;
        lamps += patchLamps(livePatchWork[patchLookAt(look) + 1]);
        for (uint ray = 0; ray < LIVE_LOOK; ++ray)
        {
            const PatchRay f = livePatchRays[look * LIVE_LOOK + ray];
            if (f.bin == 0)
                continue;  // (behind the surface)
            now.y += f.y;
            now.cocg += f.cocg;
            now.open += f.open;
            light += f.light;
            top = max(top, f.y.x);
            found[f.bin - 1] += f.sent;
            tried[f.bin - 1] += 1.0;
        }
    }

    // In a hall that gets a ten-thousandth of the day's light, one ray in thousands brings nearly all of it: a patch that has just
    // met one would light up alone. What a frame brings above twice the light known here is kept apart, and csPatchFilter spreads
    // it over the wall and over time. Nothing is lost by that.
    PatchLight rare;
    rare.y = 0.0;
    rare.cocg = 0.0;
    rare.open = 0.0;
    const float most = 2.0 * (known < 1.0 ? now.y.x - top : max(patchShown(patch).y.x, 0.0));
    if (now.y.x > most)
    {
        const float part = most / now.y.x;
        // (A sunlit leaf seen by a single ray can bring thousands of times the light there is, and colored a whole wall for half a minute.
        // How bright it is must not be cut as low as its color: a wall that lives on such rays stayed too dark for good.
        // Once the guide knows the way there, rays go often and none weighs as much. While something changes nothing is held back.)
        // (A patch that shows nothing counts as one the eye can just see: a multiple of nothing would keep it black for good. A hall fills
        // with light bounce by bounce, and folds of cloth were past their first updates before any had come.)
        const float least = LIVE_FAINT / max(meFrame.exposure.x, 1e-9);
        const float over = now.y.x - most, shown = max(0.5 * most, least);
        const bool free = known < LIVE_TOLD || liveAwake(m);
        const float limit = free ? 1.0 : min(LIVE_RAREST * shown / over, 1.0), own = free ? 1.0 : min(LIVE_RARE_COLOR * shown / over, limit);
        rare.y = now.y * ((1.0 - part) * limit);
        const PatchLight here = patchShown(patch);
        // (light too faint to see has no color to speak of: over nearly nothing it would grow without end)
        const float2 color = here.y.x > least ? clamp(here.cocg / here.y.x, -2.0, 2.0) : 0.0;
        // (what a few rays say about the color of the light is worth little: until there are more, a part of it)
        rare.cocg = now.cocg * ((1.0 - part) * own * lerp(0.3, 1.0, saturate(known / LIVE_TOLD))) + color * ((limit - own) * over);
        now.y *= part;
        now.cocg *= part;
        light *= part;  // (the rest comes with liveWide)
    }

    // Averaged over frames. The window grows slowly: the first frames did not know the later bounces yet
    const float rounding = random.next();
    float frames = known > 0.0 ? min(known + (known < 4.0 ? 1.0 : known < 16.0 ? 0.25 : 0.5), lp.cache.z * LIVE_LONG) : 1.0;
    float count = m.count > 0.0 ? min(m.count + (m.count < 4.0 ? 1.0 : m.count < 16.0 ? 0.25 : 0.5), lp.cache.z * LIVE_LONG) : 1.0;
    // A door opens, a lamp goes out: a short average of the light runs beside the long one. How far they are apart, in what single
    // frames are off, says how fast the long one follows: gently, so that chance alone hardly moves it. A threshold that cut the
    // long one short gave a settled wall a new stain every time chance went over it.
    const float is = (now.y.x + rare.y.x) * (0.282095 * LIVE_SMALL);
    const float shortly = patchShort();
    float follow = 0.0;
    uint changes = 0;
    const float2 lately = patchFloats(patch.spare.y);  // the short average, how far a frame is off it
    if (known < 4.0 || lately.x == 0.0)
        patch.spare.y = patchHalfs(float2(is, is * 0.5));
    else
    {
        const float mean = lerp(lately.x, is, 1.0 / shortly), noise = lerp(lately.y, min(abs(is - lately.x), 3.0 * lately.y + 0.02 * lately.x), 0.5 / shortly);
        const float was = (patchFloats(patch.light.x).x + patchFloats(patch.rare.x).x) * 0.282095;
        // Only where something moved or was switched lately, or the sun jumped. In a hall that gets a ten-thousandth of the day's light
        // one ray in a thousand brings nearly all of it, and to any average such a ray looks like a change.
        // (rare bright rays look like more light: that takes a clearer difference than less light)
        const float clear = mean > was ? 2.0 : 1.2;
        if (liveAwake(m))
            follow = smoothstep(0.0, 1.0, abs(mean - was) / max(clear * noise + 0.05 * was, 1e-9));
        if (follow > 0.5)
        {
            // surely another light: what was gathered before no longer counts
            frames = min(frames, shortly / follow);
            count = min(count, shortly / follow);
            ++changes;
        }
        // half way to that: it looks again in the next frame, rested or not, so that a change is not noticed late for want of looks
        else if (follow > 0.2)
            liveAsk(place, true);
        patch.spare.y = patchHalfs(float2(mean, noise));
    }
    // A lamp that was just switched needs no guess: what it can change here at most, next to the light there is, says how much
    // of the average is out of date. (Walls are not asked: a room next door is a little less calm for half a second.)
    float news = 0.0;
    for (uint s = 0; s < 8 && lp.switched[s].w > 0.0; ++s)
    {
        const float3 to = lp.switched[s].xyz - (anchor + lp.shift.xyz);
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
    if (known >= 16.0)
    {
        InterlockedAdd(liveArguments[8], 1);
        if (changes > 0)
            InterlockedAdd(liveArguments[6], 1);
    }
    const PatchLight before = patchRead(patch);
    const float part = max(1.0 / frames, follow / shortly);
    now.y = lerp(before.y, now.y, part);
    now.cocg = lerp(before.cocg, now.cocg, part);
    now.open = lerp(before.open, now.open, part);
    patchWrite(patch, now, frames, rounding);
    const PatchLight rareBefore = patchUnpack(patch.rare, patch.rareChroma);
    const float rares = frames < known ? frames : min(max(asfloat(patch.rareFrames), known) + min(frames - known, 0.5) + (frames > known ? 0.0 : 0.5), LIVE_RARE_FRAMES);
    const float rarePart = max(1.0 / max(rares, 1.0), follow / shortly);
    rare.y = lerp(rareBefore.y, rare.y, rarePart);
    rare.cocg = lerp(rareBefore.cocg, rare.cocg, rarePart);
    patch.rareFrames = asuint(rares);
    patchPack(rare, rounding, patch.rare, patch.rareChroma);
    // What lamps send straight here has little noise and is averaged over few frames: a lamp that is switched or carried around
    // reaches the walls at once, and only what bounces between them takes its time.
    const float3 lampsBefore = patchLamps(patch.spare.x), lampsNow = lerp(lampsBefore, lamps, 1.0 / lampFrames);
    patch.spare.x = patchPackLamps(lampsNow, float3(random.next2(), rounding));
    livePatches[place] = patch;
    // How much light a direction sends, as the root of its mean square: a small bright spot in it is worth more rays than an even
    // light of the same mean. One that had no ray keeps what is known, and a few that missed the spot do not forget it.
    float all = 0.0, rays2 = 0.0;
    for (uint b = 0; b < LIVE_BINS; ++b)
    {
        all += found[b];
        rays2 += tried[b];
    }
    for (uint b = 0; b < LIVE_BINS; ++b)
    {
        if (!(total > 0.0))
            guide[b] = sqrt(tried[b] > 0.0 ? found[b] / tried[b] : all / max(rays2, 1.0));
        else if (tried[b] > 0.0)
            guide[b] = sqrt(lerp(guide[b] * guide[b], found[b] / tried[b], 1.0 - pow(LIVE_GUIDE, tried[b])));
    }
    // One of the patches around it tells what it found: a gap that one ray in thousands hits is soon known to the whole wall.
    const int2 step = int2(random.next2() * 5.0) - 2;
    const uint axis = liveFace(n) / 2;
    const uint2 across = axis == 0 ? uint2(1, 2) : axis == 1 ? uint2(2, 0) : uint2(0, 1);
    float3 at = liveInCell(m, n, 0.5);
    const float3 middle = at;
    at[across.x] += float(step.x) * m.size;
    at[across.y] += float(step.y) * m.size;
    at[axis] -= dot(at - middle, n) / n[axis];
    const uint other = (step.x != 0 || step.y != 0) ? patchAt(at, anchor, up, uint(max(log2(m.size / lp.cache.x) + 0.5, 0.0)), home) : LIVE_NONE;
    if (other != LIVE_NONE && other != place)
        for (uint b = 0; b < pairs; ++b)
        {
            const float2 its = patchFloats(livePatchGuide[other * pairs + b]);
            guide[b * 2] = lerp(guide[b * 2], its.x, 0.1);
            guide[b * 2 + 1] = lerp(guide[b * 2 + 1], its.y, 0.1);
        }
    for (uint b = 0; b < pairs; ++b)
        livePatchGuide[first + b] = patchHalfs(float2(guide[b * 2], guide[b * 2 + 1]));

    livePlaces[place].light = lampsNow + lerp(max(m.light - lampsBefore, 0.0), light, max(1.0 / count, follow / shortly));
    livePlaces[place].count = count;
    livePlaces[place].kind = state | (home << 8);
    livePlaces[place].normal = livePackNormal(n);
}

// The patches beside a patch know nearly the same light, each from other rays. Together they are as calm as many more rays, and
// the stains of single patches go, which show as flicker when the camera moves and other patches take over. They count whatever
// light they have: a patch that no rare bright ray has found yet looks surely dark, and one that was just found surely bright.
struct PatchAround  // what the patches beside one know, added up
{
    PatchLight sum, wide, rare;
    float weights, wides, rares;
};
groupshared PatchAround patchAround[64];

// How far a patch takes the light of rare rays from another one: from one that is lit as it is, and hardly from one in quite another
// light. The likeness counts twice (squared). With the plain ratio a dark patch beside a wall a thousand times brighter got about as
// much from there with every update as it has itself, passed that on, and now and then a dark pillar began to glow for good.
float patchLikeness(float mine, float theirs)
{
    const float like = min(mine, theirs) / max(mine, theirs);
    return like * like;
}

// Three of the patches beside one.
PatchAround patchBeside(uint place, LivePlace m, LivePatch own, uint thread)
{
    PatchAround o = (PatchAround)0;
    const uint level = uint(max(log2(m.size / lp.cache.x) + 0.5, 0.0));
    const uint home = liveHome(m);
    const float3 n = liveUnpackNormal(m.normal), middle = liveInCell(m, n, 0.5);  // (in its home; from, outward: in render space)
    const float3 from = liveFromHome(m.anchor, home), outward = liveTurnFromHome(n, home);
    const uint axis = liveFace(n) / 2;
    const uint2 across = axis == 0 ? uint2(1, 2) : axis == 1 ? uint2(2, 0) : uint2(0, 1);
    const float shown = max(patchShown(own).y.x, 1e-9);
    const uint side = 2 * LIVE_AROUND + 1, all = side * side;
    for (uint cell = thread; cell < all; cell += PATCH_THREADS)
    {
        const int i = int(cell / side) - LIVE_AROUND, j = int(cell % side) - LIVE_AROUND;
        if (i == 0 && j == 0)
            continue;
        float3 at = middle;
        at[across.x] += float(i) * m.size;
        at[across.y] += float(j) * m.size;
        at[axis] -= dot(at - middle, n) / n[axis];
        const uint other = patchAt(at, from, outward, level, home);
        if (other == LIVE_NONE || other == place)
            continue;
        const LivePatch q = livePatches[other];
        const float3 up = liveUnpackNormal(livePlaces[other].normal);
        if (!liveSees(m, place, liveFromHome(livePlaces[other].anchor, home), liveTurnFromHome(up, home)))
            continue;  // (each has to see the other: directions between the eight it looked in can miss a wall)
        const PatchLight l = patchRead(q);
        const float facing = saturate(dot(up, n));
        const float off = abs(dot(livePlaces[other].anchor - m.anchor, n)) / m.size;
        const float w = exp(-float(i * i + j * j) * (0.5 / (1.5 * 1.5)) - 4.0 * off) * facing * facing * facing * facing * min(patchFrames(q) / 16.0, 1.0);
        o.sum.y += meScreenCarryLight(l.y, liveTurnFromHome(up, home), outward) * w;
        o.sum.cocg += l.cocg * w;
        o.sum.open += l.open * w;
        o.weights += w;
        const float like = patchLikeness(shown, max(patchShown(q).y.x, 1e-9)), some = w * max(like, 0.3);
        const PatchLight e = patchUnpack(q.rare, q.rareChroma);
        o.rare.y += e.y * some;
        o.rare.cocg += e.cocg * some;
        o.rares += some;
        if (q.wideKnown != 0)
        {
            // (not from a wall in the sun into the hall behind it. What is shown is calm, so this is safe to look at)
            const PatchLight r = patchUnpack(q.wide, q.wideChroma);
            o.wide.y += r.y * (w * like);
            o.wide.cocg += r.cocg * (w * like);
            o.wides += w * like;
        }
    }
    return o;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void csPatchFilter(uint3 id : SV_DispatchThreadID, uint index : SV_GroupIndex)
{
    const uint item = id.x / PATCH_THREADS, thread = id.x % PATCH_THREADS;
    const uint place = item < liveArguments[3] ? liveRequests[LIVE_LIST + (lp.counts.y ^ 1) * lp.counts.w + item] : 0;
    const LivePlace m = livePlaces[place];
    const LivePatch own = livePatches[place];
    const bool here = item < liveArguments[3] && liveKeys[place] != 0 && patchFrames(own) > 0.0;
    patchAround[index] = here ? patchBeside(place, m, own, thread) : (PatchAround)0;
    GroupMemoryBarrierWithGroupSync();
    if (!here || thread != 0)
        return;
    const uint level = uint(max(log2(m.size / lp.cache.x) + 0.5, 0.0));
    const uint home = liveHome(m);
    const float3 n = liveUnpackNormal(m.normal);  // (in its home; from, outward: in render space)
    const float3 from = liveFromHome(m.anchor, home), outward = liveTurnFromHome(n, home);
    const float shown = max(patchShown(own).y.x, 1e-9);
    PatchLight sum = patchRead(own), wide = patchUnpack(own.wide, own.wideChroma);
    PatchLight rare = patchUnpack(own.rare, own.rareChroma), found = rare;
    float weights = 1.0, wides = own.wideKnown, founds = 1.0;
    for (uint k = 0; k < PATCH_THREADS; ++k)
    {
        const PatchAround a = patchAround[index + k];
        sum.y += a.sum.y;
        sum.cocg += a.sum.cocg;
        sum.open += a.sum.open;
        weights += a.weights;
        wide.y += a.wide.y;
        wide.cocg += a.wide.cocg;
        wides += a.wides;
        found.y += a.rare.y;
        found.cocg += a.rare.cocg;
        founds += a.rares;
    }
    // Narrow and round things and folds of cloth have no patches beside them in their plane: the larger ones at the spot, which rays use,
    // know more. A patch that found nothing by itself would stay a black hole.
    const bool alone = weights < 4.0;
    for (uint up = 1; up < 3 && alone; ++up)
    {
        const uint larger = patchAt(m.anchor, from, outward, min(level + up, 15u), home);
        if (larger == LIVE_NONE || larger == place)
            continue;
        // (never through a wall thinner than the larger one is large)
        const LivePlace its = livePlaces[larger];
        if (!liveClear(from + outward * (0.1 * m.size), liveFromHome(its.anchor + liveUnpackNormal(its.normal) * (0.1 * m.size), home)))
            continue;
        const LivePatch q = livePatches[larger];
        // (its light as it is shown: smoothed with its own neighbours already, and calmer than what it found itself)
        PatchLight l = patchShown(q);
        const float w = min(patchFrames(q) / 16.0, 1.0);
        if (q.wideKnown != 0)
        {
            const PatchLight e = patchUnpack(q.wide, q.wideChroma);
            const float alike = 2.0 * patchLikeness(shown, max(l.y.x, 1e-9));
            wide.y += e.y * alike;
            wide.cocg += e.cocg * alike;
            wides += alike;
            l.y -= e.y * saturate(l.y.x / max(e.y.x, 1e-9));
            l.cocg -= e.cocg;
        }
        sum.y += l.y * w;
        sum.cocg += l.cocg * w;
        sum.open += l.open * w;
        weights += w;
    }
    sum.y /= weights;
    sum.cocg /= weights;
    sum.open /= weights;
    // A new patch has met one bright ray or none, and so has each beside it: by itself it would show as a colored spot. Together they know.
    const float alreadyKnows = saturate(patchFrames(own) / 64.0);
    rare.y = lerp(found.y / founds, rare.y, alreadyKnows);
    rare.cocg = lerp(found.cocg / founds, rare.cocg, alreadyKnows);
    // (a new patch by what it finds itself, or a curtain that got its light from few rays stayed black for a second)
    const float take = wides > 0.0 ? max(1.0 / (liveAwake(m) ? 3.0 : LIVE_WIDE), 1.0 / max(patchFrames(own), 1.0)) : 1.0;
    wides = max(wides, 1e-9);
    wide.y = lerp(wide.y / wides, rare.y, take);
    wide.cocg = lerp(wide.cocg / wides, rare.cocg, take);
    sum.y += wide.y;
    sum.cocg += wide.cocg;
    // On thin and folded cloth some patches start their rays from a wrong spot, however it is chosen, and stay black, or get the light of
    // another cloth: black on this one. One that lacks most of the light, in any of the three colors, of a larger one at the same spot
    // that sees the same side, shows what that one does. (Not while light changes here: the larger ones are slower to follow.)
    for (uint bigger = 1; bigger < 4 && weights < 6.0 && !liveAwake(m); ++bigger)
    {
        const uint larger = patchAt(m.anchor, from, outward, min(level + bigger, 15u), home);
        if (larger == LIVE_NONE || larger == place || patchFrames(livePatches[larger]) < 8.0 || livePatches[larger].shownMore == 0)
            continue;
        const PatchLight l = patchShown(livePatches[larger]);
        const float3 its = max(meYCoCgToRgb(float3(l.y.x, l.cocg)), 0.0), mine = max(meYCoCgToRgb(float3(sum.y.x, sum.cocg)), 0.0);
        const float3 part = mine / max(its, max(1e-9, 0.05 * l.y.x));
        const float lacks = 1.0 - smoothstep(0.2, 0.4, min(part.x, min(part.y, part.z)));
        if (!(lacks > 0.0))
            break;
        const LivePlace there = livePlaces[larger];
        if (!liveClear(from + outward * (0.1 * m.size), liveFromHome(there.anchor + liveUnpackNormal(there.normal) * (0.1 * m.size), home)))
            continue;
        sum.y = lerp(sum.y, l.y, lacks);
        sum.cocg = lerp(sum.cocg, l.cocg, lacks);
        sum.open = lerp(sum.open, l.open, lacks);
        break;
    }
    if (own.shownMore != 0)
    {
        const PatchLight before = patchShown(own);
        const float part = max((liveAwake(m) ? 2.0 : 1.0) / LIVE_SHOWN_FRAMES, 1.0 / max(patchFrames(own), 1.0));
        sum.y = lerp(before.y, sum.y, part);
        sum.cocg = lerp(before.cocg, sum.cocg, part);
        sum.open = lerp(before.open, sum.open, part);
    }
    LiveRandom random = liveRandom(place, lp.table.z * 2);
    const float scale = LIVE_SMALL * (1.0 + random.next() * (1.0 / 1024.0));
    livePatches[place].shown = uint2(patchHalfs(sum.y.xy * scale), patchHalfs(sum.y.zw * scale));
    livePatches[place].shownChroma = patchHalfs(sum.cocg * scale);
    livePatches[place].shownMore = patchHalfs(float2(sum.open, 1.0));
    uint2 y;
    uint cocg;
    patchPack(wide, random.next(), y, cocg);
    livePatches[place].wide = y;
    livePatches[place].wideChroma = cocg;
    livePatches[place].wideKnown = 1;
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
    PatchLight l;
    l.y = 0.0;
    l.cocg = 0.0;
    l.open = 0.0;
    float weights = 0.0;
    // The patches around the pixel, each by how close it is (a quadratic spline over 3 x 3 cells): no line shows between them, and
    // without chance there is no noise to average away, which would show again wherever the camera uncovers something. Two sizes
    // where one gives way to the next.
    const float size = log2(max(px.depth / lp.cache.y, 1.0)), larger = patchLarger(size);
    const uint home = livePixelHome(fp, px.position);
    const float3 here = liveToHome(px.origin, home), facingHome = liveTurnToHome(px.normal, home);
    const uint axis = liveFace(facingHome) / 2;
    const uint2 across = axis == 0 ? uint2(1, 2) : axis == 1 ? uint2(2, 0) : uint2(0, 1);
    for (uint k = 0; k < 2; ++k)
    {
        const float share = k == 0 ? 1.0 - larger : larger;
        if (!(share > 0.0))
            continue;
        const uint level = min(uint(size) + k, 15u);
        const float cell = liveSize(level);
        const float2 f = frac(float2(here[across.x], here[across.y]) / cell);
        const float3 wx = float3(0.5 * (1.0 - f.x) * (1.0 - f.x), 0.75 - (f.x - 0.5) * (f.x - 0.5), 0.5 * f.x * f.x);
        const float3 wy = float3(0.5 * (1.0 - f.y) * (1.0 - f.y), 0.75 - (f.y - 0.5) * (f.y - 0.5), 0.5 * f.y * f.y);
        PatchLight sum;
        sum.y = 0.0;
        sum.cocg = 0.0;
        sum.open = 0.0;
        float all = 0.0;
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
            {
                const float near = wx[i] * wy[j];
                if (near < 0.002)
                    continue;
                float3 at = here;
                at[across.x] += float(i - 1) * cell;
                at[across.y] += float(j - 1) * cell;
                at[axis] -= dot(at - here, facingHome) / facingHome[axis];
                const uint place = patchAt(at, px.origin, px.normal, level, home);
                if (place == LIVE_NONE)
                    continue;
                const float3 up = liveUnpackNormal(livePlaces[place].normal);
                const float off = abs(dot(here - livePlaces[place].anchor, up)) / livePlaces[place].size;
                const float facing = saturate(dot(up, facingHome));
                // (one that was just made says little yet: its few rays would show as a stain when the camera moves)
                const float sure = saturate(patchFrames(livePatches[place]) / 8.0);
                const float w = near * (facing * facing * facing * facing * exp(-2.0 * off) + 1e-4) * (sure * sure + 1e-3);
                const PatchLight one = patchShown(livePatches[place]);
                sum.y += meScreenCarryLight(one.y, liveTurnFromHome(up, home), px.normal) * w;
                sum.cocg += one.cocg * w;
                sum.open += one.open * w;
                all += w;
            }
        if (!(all > 0.0))
            continue;
        l.y += sum.y * (share / all);
        l.cocg += sum.cocg * (share / all);
        l.open += sum.open * (share / all);
        weights += share;
    }
    for (uint k = 0; k < 3 && weights == 0.0; ++k)  // right here, and larger ones
    {
        const uint place = patchAt(here, px.origin, px.normal, patchLevel(px.depth, 1.0) + k, home);
        if (place == LIVE_NONE)
            continue;
        l = patchShown(livePatches[place]);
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
            is = liveRadiance(liveSurface(h, px.origin, direction, h.t * 0.5), px.depth + h.t, liveCoarse(h.t), random);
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
