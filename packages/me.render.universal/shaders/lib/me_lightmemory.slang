// The memory of light (docs/design/ssgi.md, section 26): a grid of probes around the camera with the light that arrives there, found with
// rays through the scene (me.livelight: me_livememory.slang), so that screen-space global illumination knows light that is not in the
// picture (or behind something in it). In three sizes: a level is twice as coarse as the one before it and reaches twice as far. The trace
// takes a direction the picture cannot answer from the probes around the pixel (meMemoryAt).
//
// Grid space is render space + shift: it stays where it is when the render origin moves. Cells are addressed around (a cell
// keeps its texel while the grid follows the camera). Light is kept in nits, so that a change of the exposure does not matter.
//
// The last level rides along with a car or a train the camera is in (MEFrame::lightMemoryHome), and lights only what is in it: probes that
// stay in the world are now in the cabin, now under the sky, and the cabin was as bright as the street. Its cells, and the directions
// its probes see far in, turn with it; the directions light comes from are the world's.
#pragma once
#include "me_screen.slang"

static const int ME_MEMORY_LEVELS = 4;   // = kMemoryLevels in ScreenSpaceGI.cpp, as the others here
static const int ME_MEMORY_HOME = 3;     // the last level: see below; the ones before it stay in the world
static const int ME_MEMORY_PROBES = 16;  // of a level on a side
static const int ME_MEMORY_OCTA = 8;     // texels of a probe's map of distances on a side
static const float ME_MEMORY_FAR = 2.0;  // the farthest distance in it, in probe spacings

struct MELightMemory
{
    float4 shift;      // xyz = grid space - render space, w = 1: there is a memory
    float4 size;       // x = from probe to probe in the first level (m), z = 1: everything is forgotten, w = share forgotten this frame
    int4 corner[4];    // each level's first probe
    int4 before[4];    // and last frame's
};

// From probe to probe, m.
float meMemorySize(int level)
{
    return level == ME_MEMORY_HOME ? meFrame.lightMemoryHome[4].w : meFrame.lightMemory.w * float(1 << level);
}
// Render space <-> the space of the level that rides along.
float3 meMemoryTurnHome(float3 v)
{
    return float3(dot(meFrame.lightMemoryHome[0].xyz, v), dot(meFrame.lightMemoryHome[1].xyz, v), dot(meFrame.lightMemoryHome[2].xyz, v));
}
float3 meMemoryTurnBack(float3 v)
{
    return meFrame.lightMemoryHome[0].xyz * v.x + meFrame.lightMemoryHome[1].xyz * v.y + meFrame.lightMemoryHome[2].xyz * v.z;
}
float3 meMemoryHomeShift() { return float3(meFrame.lightMemoryHome[0].w, meFrame.lightMemoryHome[1].w, meFrame.lightMemoryHome[2].w); }
float3 meMemoryToHome(float3 p) { return meMemoryTurnHome(p) + meMemoryHomeShift(); }
float3 meMemoryFromHome(float3 p) { return meMemoryTurnBack(p - meMemoryHomeShift()); }
// How far a place of that space is in it (0..1).
float meMemoryInHome(float3 home)
{
    if (meFrame.lightMemoryHome[4].w <= 0.0)
        return 0.0;
    const float3 inside = min(home - meFrame.lightMemoryHome[3].xyz, meFrame.lightMemoryHome[4].xyz - home);
    return saturate(1.0 + min(inside.x, min(inside.y, inside.z)) / 0.05);
}

// The texels of a probe: 0 = luminance harmonics (nits), 1 = chroma, share of the directions that see the sky, how good a place it
// is (0: inside a wall, or not made yet), 2 = what its rays keep for themselves (me_livememory.slang; x = turns averaged).
int3 meMemoryProbeTexel(int3 cell, int level, int part)
{
    return int3(cell.xy & (ME_MEMORY_PROBES - 1), (cell.z & (ME_MEMORY_PROBES - 1)) + ME_MEMORY_PROBES * (level + ME_MEMORY_LEVELS * part));
}

// The texels of a probe's distances: how far it sees in each direction, octahedral; mean and mean of the square, m.
int3 meMemoryDistanceTexel(int3 cell, int level, int2 texel)
{
    const int3 at = meMemoryProbeTexel(cell, level, 0);
    return int3(at.xy * ME_MEMORY_OCTA + texel, at.z);
}

struct MEMemorySample
{
    float4 light;  // luminance harmonics
    float2 chroma;
    float sky;     // share of the directions that see the sky
    float known;   // 0..1: how far there are probes that know the place. The others are times this
};

// The light from a direction (YCoCg, nits), times how far it is known.
float3 meMemoryFrom(MEMemorySample m, float3 direction)
{
    const float light = max(dot(m.light, float4(0.282095, 0.488603 * direction)), 0.0);
    return float3(light, m.chroma * (light / max(m.light.x, 1e-6)));
}

MEMemorySample meMemoryNone()
{
    MEMemorySample m;
    m.light = 0;
    m.chroma = 0;
    m.sky = m.known = 0.0;
    return m;
}

// How likely a place this far from the probe, in this direction, is not behind something: from what the probe's rays met. (Without it
// the light above a roof came through into the room under it.)
float meMemorySeen(Texture3D<float4> distances, int level, int3 cell, float3 fromProbe)
{
    const float distance = length(fromProbe);
    const float2 at = meOctEncode(fromProbe / max(distance, 1e-4)) * float(ME_MEMORY_OCTA) - 0.5;
    const int2 first = int2(floor(at));
    const float2 f = at - float2(first);
    float2 mean = 0.0;
    for (int i = 0; i < 4; ++i)
    {
        const int2 o = int2(i & 1, i >> 1);
        int2 t = first + o;
        // (over an edge the map goes on at the mirrored place of the same edge)
        if (t.x < 0 || t.x >= ME_MEMORY_OCTA)
            t = int2(t.x < 0 ? 0 : ME_MEMORY_OCTA - 1, ME_MEMORY_OCTA - 1 - t.y);
        if (t.y < 0 || t.y >= ME_MEMORY_OCTA)
            t = int2(ME_MEMORY_OCTA - 1 - t.x, t.y < 0 ? 0 : ME_MEMORY_OCTA - 1);
        const float2 w = select(o == 1, f, 1.0 - f);
        mean += w.x * w.y * distances.Load(int4(meMemoryDistanceTexel(cell, level, t), 0)).xy;
    }
    if (distance <= mean.x)
        return 1.0;
    const float over = distance - mean.x, spread = max(mean.y - mean.x * mean.x, 1e-4);
    const float p = spread / (spread + over * over);
    return p * p * p;
}

// The light around a place (grid space): the eight probes next to it, those behind its surface, behind a wall and in walls hardly counted.
// normal: of the surface; 0 for a leaf or a cloth, which is lit from all around. `corners`: each level's first probe, `spacing`: from probe
// to probe in the first level.
MEMemorySample meMemoryAt(float4 corners[3], float spacing, Texture3D<float4> probes, Texture3D<float4> distances, float3 position, float3 normal)
{
    const bool surface = dot(normal, normal) > 0.25;
    MEMemorySample sum = meMemoryNone();
    float left = 1.0, outside = 1.0;  // what a coarser level still has to give; how far the place is out of all of them
    float most = 1e30;                // light a coarser level may tell of
    const float3 atHome = meMemoryToHome(position - meFrame.lightMemory.xyz);
    const float inHome = meMemoryInHome(atHome) * meFrame.lightMemoryHome[3].w;
    for (int k = inHome > 0.0 ? -1 : 0; k < ME_MEMORY_HOME && left > 0.01; ++k)
    {
        const bool home = k < 0;
        const int level = home ? ME_MEMORY_HOME : k;
        const float size = home ? meFrame.lightMemoryHome[4].w : spacing * float(1 << level), off = 0.25 * size;
        const float3 n = home ? meMemoryTurnHome(normal) : normal;
        const float3 p = ((home ? atHome : position) + n * off) / size - 0.5;
        const float3 first = home ? meFrame.lightMemoryHome[5].xyz : corners[level].xyz;
        // inside the level, fading over its last cell
        const float3 inside = min(p - first, first + float(ME_MEMORY_PROBES - 1) - p);
        const float here = saturate(min(inside.x, min(inside.y, inside.z))) * (home ? inHome : 1.0);
        if (here <= 0.0)
            continue;
        outside *= 1.0 - here;
        const int3 base = int3(floor(p));
        const float3 f = p - float3(base);
        MEMemorySample m = meMemoryNone();
        float weights = 0.0, roots = 0.0, clear = 0.0;
        float weight[8], seen[8];
        float4 lights[8], abouts[8];
        for (int i = 0; i < 8; ++i)
        {
            weight[i] = 0.0;
            const int3 o = int3(i & 1, (i >> 1) & 1, i >> 2);
            const int3 cell = base + o;
            const float4 chroma = probes.Load(int4(meMemoryProbeTexel(cell, level, 1), 0));
            if (chroma.w <= 0.0)
                continue;
            const float3 t = select(o == 1, f, 1.0 - f);
            const float3 toProbe = (float3(o) - f) * size + n * off;
            const float front = surface ? saturate(dot(toProbe, n) / off) : 1.0;  // (0: behind the surface)
            // (from a little way off the surface, which the probe hardly tells from the surface itself)
            const float open = meMemorySeen(distances, level, cell, n * (0.5 * off) - toProbe);
            const float w = (t.x * t.y * t.z + 1e-4) * chroma.w * (front * front + 1e-3) * (open + 1e-4);
            weight[i] = w;
            seen[i] = open;
            lights[i] = probes.Load(int4(meMemoryProbeTexel(cell, level, 0), 0));
            abouts[i] = chroma;
            weights += w;
            const float certain = w * (open * open + 1e-3);
            roots += certain * sqrt(sqrt(max(lights[i].x, 0.0)));
            clear += certain;
        }
        if (weights <= 0.0)
            continue;
        // The day outside is ten thousand times brighter than a dark hall: a hundredth of it that comes past a corner, or from a probe under
        // the floor, is a white stain. A probe far brighter than the others around the place must be seen well.
        // (Measured by the mean of their fourth roots, which neither one bright nor one dark probe decides alone.)
        const float root = roots / max(clear, 1e-12), usual = root * root * root * root;
        for (int j = 0; j < 8; ++j)
        {
            if (weight[j] <= 0.0)
                continue;
            const float w = weight[j], dim = min(1.0, lerp(2.0, 12.0, smoothstep(0.6, 1.0, seen[j])) * usual / max(lights[j].x, 1e-9));
            m.light += (w * dim) * lights[j];
            m.chroma += (w * dim) * abouts[j].xy;
            m.sky += w * abouts[j].z;
        }
        // (little: all of them are behind something, or nearly. One that sees the place from the far corner of its cell is enough: what the
        // coarser levels say is worse, their probes are more often under the floor or behind the wall)
        const float sure = saturate(weights * 200.0);
        const float share = left * here * max(sure, 1e-6) / weights;
        const float dim = min(1.0, most * weights / max(m.light.x, 1e-9));
        // (nor may a coarser level be far brighter than the finer one: a probe under a floor saw the sunlit yard, and the corner over it was white)
        most = min(most, 4.0 * dim * m.light.x / weights);
        sum.light += share * dim * m.light;
        sum.chroma += share * dim * m.chroma;
        sum.sky += share * m.sky;
        sum.known += share * weights;
        left -= left * here * sure;
    }
    // (inside the grid the probes answer, however few of them see the place: what else could be said there is a guess at the sky)
    const float scale = sum.known > 0.0 ? (1.0 - outside) / sum.known : 0.0;
    sum.light *= scale;
    sum.chroma *= scale;
    sum.sky *= scale;
    sum.known *= scale;
    return sum;
}
