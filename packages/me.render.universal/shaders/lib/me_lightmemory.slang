// The memory of light (docs/design/ssgi.md, section 26): a grid of probes around the camera with the light that arrives there, found with
// rays through the scene (me.livelight: me_livememory.slang), so that screen-space global illumination knows light that is not in the
// picture (or behind something in it). In three sizes: a level is twice as coarse as the one before it and reaches twice as far. The trace
// takes a direction the picture cannot answer from the probes around the pixel (meMemoryAt).
//
// Grid space is render space + shift: it stays where it is when the render origin moves. Cells are addressed around (a cell
// keeps its texel while the grid follows the camera). Light is kept in nits, so that a change of the exposure does not matter.
#pragma once
#include "me_screen.slang"

static const int ME_MEMORY_LEVELS = 3;   // = kMemoryLevels in ScreenSpaceGI.cpp, as the others here
static const int ME_MEMORY_PROBES = 16;  // of a level on a side
static const int ME_MEMORY_OCTA = 8;     // texels of a probe's map of distances on a side
static const float ME_MEMORY_FAR = 2.0;  // the farthest distance in it, in probe spacings

struct MELightMemory
{
    float4 shift;      // xyz = grid space - render space, w = 1: there is a memory
    float4 size;       // x = from probe to probe in the first level (m), z = 1: everything is forgotten, w = share forgotten this frame
    int4 corner[3];    // each level's first probe
    int4 before[3];    // and last frame's
};

// The texels of a probe: 0 = luminance harmonics (nits), 1 = chroma, share of the directions that see the sky, how good a place it
// is (0: inside a wall, or not made yet), 2 = harmonics of how well each direction is known (all alike; above that the turns averaged).
int3 meMemoryProbeTexel(int3 cell, int level, int part)
{
    return int3(cell.xy & (ME_MEMORY_PROBES - 1), (cell.z & (ME_MEMORY_PROBES - 1)) + ME_MEMORY_PROBES * (level + ME_MEMORY_LEVELS * part));
}

// The texels of a probe's distances (filled by rays): how far it sees in each direction, octahedral; mean and mean of the square, m.
int3 meMemoryDistanceTexel(int3 cell, int level, int2 texel)
{
    const int3 at = meMemoryProbeTexel(cell, level, 0);
    return int3(at.xy * ME_MEMORY_OCTA + texel, at.z);
}

struct MEMemorySample
{
    float4 light;  // luminance harmonics, as far as known
    float2 chroma;
    float4 known;  // harmonics
    float sky;     // share of the known directions that see the sky
};

// The light from a direction (YCoCg, nits), as far as it is known (w: 0..1). The two add up with what is assumed of the rest.
float4 meMemoryFrom(MEMemorySample m, float3 direction)
{
    const float4 basis = float4(0.282095, 0.488603 * direction);
    const float known = saturate(dot(m.known, basis));
    const float light = max(dot(m.light, basis), 0.0);
    return float4(light, m.chroma * (light / max(m.light.x, 1e-6)), known);
}

MEMemorySample meMemoryNone()
{
    MEMemorySample m;
    m.light = m.known = 0;
    m.chroma = 0;
    m.sky = 0.0;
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

// Around a place in the air, or a leaf (grid space): the eight probes next to it. `corners`: each level's first probe, `size`: from
// probe to probe in the first level.
MEMemorySample meMemoryInAir(float4 corners[3], float size, Texture3D<float4> probes, float3 position)
{
    MEMemorySample sum = meMemoryNone();
    float left = 1.0;
    for (int level = 0; level < ME_MEMORY_LEVELS && left > 0.01; ++level)
    {
        const float3 p = position / (size * float(1 << level)) - 0.5;
        const float3 first = corners[level].xyz;
        const float3 inside = min(p - first, first + float(ME_MEMORY_PROBES - 1) - p);
        const float share = left * saturate(min(inside.x, min(inside.y, inside.z)));
        if (share <= 0.0)
            continue;
        const int3 base = int3(floor(p));
        const float3 f = p - float3(base);
        MEMemorySample m = meMemoryNone();
        float weights = 0.0;
        for (int i = 0; i < 8; ++i)
        {
            const int3 o = int3(i & 1, (i >> 1) & 1, i >> 2);
            const float4 chroma = probes.Load(int4(meMemoryProbeTexel(base + o, level, 1), 0));
            const float3 t = select(o == 1, f, 1.0 - f);
            const float w = t.x * t.y * t.z * chroma.w;
            if (w <= 0.0)
                continue;
            m.light += w * probes.Load(int4(meMemoryProbeTexel(base + o, level, 0), 0));
            m.known += w * probes.Load(int4(meMemoryProbeTexel(base + o, level, 2), 0));
            m.chroma += w * chroma.xy;
            m.sky += w * chroma.z;
            weights += w;
        }
        const float sure = saturate(weights * 8.0);
        if (sure < 1e-3)
            continue;
        const float k = share * sure / weights;
        sum.light += k * m.light;
        sum.known += k * m.known;
        sum.chroma += k * m.chroma;
        sum.sky += k * m.sky;
        left -= share * sure;
    }
    return sum;
}

// Around a surface (render space): the eight probes next to it, those behind it, behind a wall and in walls hardly counted.
MEMemorySample meMemoryAt(MELightMemory lm, Texture3D<float4> probes, Texture3D<float4> distances, float3 position, float3 normal)
{
    MEMemorySample sum = meMemoryNone();
    float left = 1.0;  // what a coarser level still has to give
    for (int level = 0; level < ME_MEMORY_LEVELS && left > 0.01; ++level)
    {
        const float size = lm.size.x * float(1 << level), off = 0.25 * size;
        const float3 p = (position + lm.shift.xyz + normal * off) / size - 0.5;
        const float3 first = float3(lm.corner[level].xyz);
        // inside the level, fading over its last cell
        const float3 inside = min(p - first, first + float(ME_MEMORY_PROBES - 1) - p);
        const float share = left * saturate(min(inside.x, min(inside.y, inside.z)));
        if (share <= 0.0)
            continue;
        const int3 base = int3(floor(p));
        const float3 f = p - float3(base);
        MEMemorySample m = meMemoryNone();
        float weights = 0.0;
        for (int i = 0; i < 8; ++i)
        {
            const int3 o = int3(i & 1, (i >> 1) & 1, i >> 2);
            const int3 cell = base + o;
            const float4 chroma = probes.Load(int4(meMemoryProbeTexel(cell, level, 1), 0));
            if (chroma.w <= 0.0)
                continue;
            const float3 t = select(o == 1, f, 1.0 - f);
            const float3 toProbe = (float3(o) - f) * size + normal * off;
            const float front = saturate(dot(toProbe, normal) / off);  // (0: behind the surface)
            // (from a little way off the surface, which the probe hardly tells from the surface itself)
            const float open = meMemorySeen(distances, level, cell, normal * (0.5 * off) - toProbe);
            const float w = (t.x * t.y * t.z + 1e-4) * chroma.w * (front * front + 1e-3) * (open + 1e-4);
            m.light += w * probes.Load(int4(meMemoryProbeTexel(cell, level, 0), 0));
            m.known += w * probes.Load(int4(meMemoryProbeTexel(cell, level, 2), 0));
            m.chroma += w * chroma.xy;
            m.sky += w * chroma.z;
            weights += w;
        }
        // (nothing but probes behind walls: better none)
        const float sure = saturate(weights * 100.0);
        if (sure < 1e-3)
            continue;
        const float k = share * sure / weights;
        sum.light += k * m.light;
        sum.known += k * m.known;
        sum.chroma += k * m.chroma;
        sum.sky += k * m.sky;
        left -= share * sure;
    }
    return sum;
}
