// Multi Engine shader library: light probes, the light that reaches places in the world (docs/design/light-probes.md). Asked
// by me_baselight.slang only; everything else asks there.
//
// Probes stand in grids (volumes that may be placed, turned and moved). A grid is stored in bricks of 4 x 4 x 4 probes (3 x 3 x 3
// cells; neighbours share their outer probes), only where there is something to know, larger ones where nothing is near. Bricks
// are kept in tiles, those around the camera are loaded. A pixel finds its volumes in a coarse grid over the world, its tile in
// the volume's directory, its brick in the tile's index, and blends the 8 probes around it:
//   - in most cells with the GPU's own filtering, three fetches (probes inside walls hold their neighbours' light)
//   - in cells where something stands between the probes ("guarded") one by one, leaving out those that do not see the pixel:
//     every probe has a small map of what stands around it. That is what keeps light out of the next room.
#pragma once
#include "me_core.slang"

// Rows of RGBA32F, ME_PROBE_ROW to a line (ProbeLights.cpp): cells of the coarse grid, lists of volumes, volumes, their
// tiles, the bricks of tiles, the probes of bricks with guarded cells.
[[vk::binding(26, 0)]] Texture2D<float4> meProbeTable;
[[vk::binding(27, 0)]] Texture3D<float4> meProbeLight;            // bricks, 4 x 4 x 12 texels: three parts of 4 x 4 x 4
[[vk::binding(28, 0)]] Texture2DArray<float4> meProbeVisibility;  // maps of 13 x 13 texels: how near things are (ProbeGrid.h)
static const uint ME_PROBE_ROW = 1024;
static const float ME_PROBE_TO_VIEWER = 0.3;  // ProbeGrid::kToViewer

// The light at a place: a surface facing n gets l0 + dot(l1, n) in the simplest reading; l0 is the average over all directions
// (irradiance / pi, nits). `weight`: how much of the place's light the probes know; the rest is somebody else's.
struct MEProbeSample
{
    float3 l0;
    float3 l1x;  // rgb of the part along the world's x
    float3 l1y;
    float3 l1z;
    float weight;
};

bool meProbesOn() { return meUsesProbes && meFrame.probes[2].x > 0.5; }
float4 meProbeRow(uint i) { return meProbeTable.Load(int3(int(i % ME_PROBE_ROW), int(i / ME_PROBE_ROW), 0)); }

float2 meProbeOcta(float3 d)
{
    float2 p = d.xy / (abs(d.x) + abs(d.y) + abs(d.z));
    if (d.z < 0.0)
        p = (1.0 - abs(p.yx)) * select(p >= 0.0, float2(1, 1), float2(-1, -1));
    return p * 0.5 + 0.5;
}

// One volume's light at a place, added to `sum` with what its weight leaves free. n = 0: a place in the air. toViewer: half the way
// to the camera, 0 when it does not see the place.
void meProbeVolume(uint row, float3 p, float3 n, float3 toViewer, inout MEProbeSample sum)
{
    const float4 r0 = meProbeRow(row), r1 = meProbeRow(row + 1), r2 = meProbeRow(row + 2);
    const float4 size = meProbeRow(row + 3);   // cells, first row of the tiles
    const float4 about = meProbeRow(row + 4);  // tiles along x, along y * 256 + bricks a side of a tile, 1 / width of the edge (cells), strength
    const float4 more = meProbeRow(row + 5);   // how far off the surface it is asked (cells), how fast hidden probes fade, spacing, range (m)
    // in cells of the grid
    float3 g = float3(dot(r0, float4(p, 1.0)), dot(r1, float4(p, 1.0)), dot(r2, float4(p, 1.0)));
    const float3 inside = min(g, size.xyz - g);
    const float edge = min(inside.x, min(inside.y, inside.z));
    if (edge < 0.0)
        return;
    // a little off the surface: the probes behind it are then behind it for certain
    const float3 normal = float3(dot(r0.xyz, n), dot(r1.xyz, n), dot(r2.xyz, n)) * more.z;  // along the grid's axes
    // And a little towards the camera: what is seen has free air before it, which tells the sides of thin and folded things (a
    // curtain, leaves) apart where the normal does not.
    const float free = length(toViewer);
    const float3 way = toViewer * (min(free, ME_PROBE_TO_VIEWER * more.z) / max(free, 1e-6));
    const float3 view = float3(dot(r0.xyz, way), dot(r1.xyz, way), dot(r2.xyz, way));
    const float offset = more.x * dot(normal, normal) + dot(view, normal);
    g += normal * more.x + view;
    g = clamp(g, 0.0, size.xyz - 1e-3);
    const uint3 place = uint3(g) / 3;  // its smallest brick
    const uint tileBricks = uint(about.y) & 255, tilesY = uint(about.y) >> 8;
    const uint3 tile = place / tileBricks;
    const float4 entry = meProbeRow(uint(size.w) + tile.x + uint(about.x) * (tile.y + tilesY * tile.z));
    if (entry.x < 0.5)
        return;
    // A tile is lit as far as its neighbours are there: its corners hold how far (tiles that arrive late come in softly).
    float there = 1.0;
    if (min(entry.z, entry.w) < 16777215.0)
    {
        const float3 t = saturate((g / 3.0 - float3(tile * tileBricks)) / float(tileBricks));
        const uint low = uint(entry.z), high = uint(entry.w);
        const float4 a = float4(low & 63, (low >> 6) & 63, (low >> 12) & 63, low >> 18), b1 = float4(high & 63, (high >> 6) & 63, (high >> 12) & 63, high >> 18);
        const float4 z = lerp(a, b1, t.z);
        const float2 y = lerp(z.xy, z.zw, t.y);
        there = lerp(y.x, y.y, t.x) / 63.0;
    }
    if (more.w > 0.0)
        there *= saturate((1.0 - length(p - meFrame.probes[0].xyz - meFrame.cameraPos.xyz) / more.w) * 5.0);
    const uint index = uint(entry.x) - 1, fine = index & 63;  // the index' cells are 2^fine of the smallest bricks
    const uint side0 = tileBricks >> fine;
    const uint3 within = (place - tile * tileBricks) >> fine;
    const float4 brick = meProbeRow(index - fine + within.x + side0 * (within.y + side0 * within.z));
    if (brick.x < 0.5)
        return;
    const uint bitsLow = uint(brick.z), bitsHigh = uint(brick.w);
    const float level = exp2(float(bitsLow >> 14));  // a brick of level l covers 2^l bricks a side
    const float3 b = min((g - floor(float3(place) / level) * (3.0 * level)) / level, 2.9999);
    const uint3 c = uint3(b);
    const uint bit = c.x + 3 * c.y + 9 * c.z;
    const bool guarded = ((bit < 14 ? bitsLow >> bit : bitsHigh >> (bit - 14)) & 1) != 0;

    const uint side = uint(meFrame.probes[2].y);  // bricks a side of the textures' layers
    const uint slot = uint(brick.x) - 1;
    const uint3 at = uint3(slot % side, (slot / side) % side, slot / (side * side)) * uint3(4, 4, 12);
    float4 t0 = 0.0, t1 = 0.0, t2 = 0.0;
    float known = 1.0;
    if (!guarded)
    {
        const float3 scale = float3(meFrame.probes[2].zz, meFrame.probes[2].w);
        const float3 uvw = (float3(at) + 0.5 + b) * scale;
        t0 = meProbeLight.SampleLevel(meSkySampler, uvw, 0);
        t1 = meProbeLight.SampleLevel(meSkySampler, uvw + float3(0, 0, 4.0 * scale.z), 0);
        t2 = meProbeLight.SampleLevel(meSkySampler, uvw + float3(0, 0, 8.0 * scale.z), 0);
    }
    else
    {
        const uint maps = uint(brick.y);  // the first of the 64 rows about its probes
        const uint mapSide = side * 4;    // maps a side of a layer
        const float3 f = b - float3(c);
        float total = 0.0;
        known = 0.0;
        for (uint i = 0; i < 8; ++i)
        {
            const uint3 corner = uint3(i & 1, (i >> 1) & 1, i >> 2);
            const uint3 q = c + corner;
            const float3 w3 = lerp(1.0 - f, f, float3(corner));
            const float w = w3.x * w3.y * w3.z;
            if (w < 1e-7)
                continue;
            const uint probe = q.x + 4 * q.y + 16 * q.z;
            const float4 how = meProbeRow(maps + probe);  // its map, and how far off its place it was measured
            const float of = how.x;
            if (of < -1.5)  // a probe that knows nothing: out of the reach of those placed by hand
                continue;
            known += w;
            // How far the place is behind what stands that way (as a share of the way there), and how far the probe is under the
            // surface (cells): both let it count less and less, never quite nothing. Where no probe sees the place the least
            // hidden one speaks for it. (0: inside something, with the light of what is around it; below: inside a wall)
            float hidden = of < -0.5 ? 60.0 : 0.0;
            if (of > 0.5)
            {
                const float3 to = b - float3(q) - how.yzw;
                const float far = length(to);
                const float3 d = far > 1e-4 ? to / far : float3(0, 0, 1);
                const uint map = uint(of) - 1;
                const float2 texel = float2(float(map % mapSide), float((map / mapSide) % mapSide)) * 13.0 + 0.5 + meProbeOcta(d) * 12.0;
                const float near = meProbeVisibility.SampleLevel(meSkySampler, float3(texel * meFrame.probes[3].x, float(map / (mapSide * mapSide))), 0).x;
                const float behind = max((abs(to.x) + abs(to.y) + abs(to.z)) * near - 1.0, 0.0);
                const float under = max(dot(to, normal) - offset, 0.0);
                hidden = min((behind + under) * more.y, 50.0);
            }
            const float weight = w * exp(-hidden);
            const int4 load = int4(int3(at + q), 0);
            t0 += meProbeLight.Load(load) * weight;
            t1 += meProbeLight.Load(load + int4(0, 0, 4, 0)) * weight;
            t2 += meProbeLight.Load(load + int4(0, 0, 8, 0)) * weight;
            total += weight;
        }
        if (total <= 0.0)
            return;
        const float over = 1.0 / total;
        t0 *= over;
        t1 *= over;
        t2 *= over;
    }
    const float take = (1.0 - sum.weight) * known * there * saturate(edge * about.z);
    const float k = take * about.w * entry.y;
    // the harmonics are in the grid's axes: turned into the world's
    const float3 lx = float3(t0.w, t1.xy), ly = float3(t1.zw, t2.x), lz = t2.yzw;
    const float turn = k * more.z;
    sum.l0 += t0.rgb * k;
    sum.l1x += (lx * r0.x + ly * r1.x + lz * r2.x) * turn;
    sum.l1y += (lx * r0.y + ly * r1.y + lz * r2.y) * turn;
    sum.l1z += (lx * r0.z + ly * r1.z + lz * r2.z) * turn;
    sum.weight += take;
}

// What the probes know about a place: of all volumes there, the first in their order, the next where it fades out.
// toViewer: half the way from a surface to the camera that sees it, or 0.
MEProbeSample meProbesAt(float3 positionWS, float3 normalWS, float3 toViewer = 0.0)
{
    MEProbeSample s;
    s.l0 = s.l1x = s.l1y = s.l1z = 0.0;
    s.weight = 0.0;
    if (!meProbesOn())
        return s;
    const float3 p = positionWS + meFrame.probes[0].xyz;  // from the table's own origin
    const float3 q = (p - meFrame.probes[1].xyz) * meFrame.probes[0].w;
    const uint3 dims = uint3(uint(meFrame.probes[1].w) & 255, (uint(meFrame.probes[1].w) >> 8) & 255, uint(meFrame.probes[1].w) >> 16);
    if (any(q < 0.0) || any(q >= float3(dims)))
        return s;
    const uint3 cell = uint3(q);
    const float4 found = meProbeRow(uint(meFrame.probes[3].y) + cell.x + dims.x * (cell.y + dims.y * cell.z));
    const uint count = uint(found.x);
    for (uint i = 0; i < count && s.weight < 0.999; ++i)
    {
        float row;
        if (count <= 3)
            row = i == 0 ? found.y : i == 1 ? found.z : found.w;
        else
        {
            const float4 four = meProbeRow(uint(found.y) + i / 4);
            const uint k = i % 4;
            row = k == 0 ? four.x : k == 1 ? four.y : k == 2 ? four.z : four.w;
        }
        meProbeVolume(uint(row), p, normalWS, toViewer, s);
    }
    return s;
}

// What a surface with this normal gets (irradiance / pi, nits): the light from one side stays on that side, where plain L1
// harmonics would spread it ("Reconstructing diffuse lighting from spherical harmonic data", Geomerics).
float meProbeChannel(float l0, float3 l1, float3 n)
{
    if (l0 <= 1e-9)
        return 0.0;
    const float size = length(l1);
    if (size <= 1e-9)
        return l0;
    const float share = min(size * 0.5 / l0, 0.9999);  // 1: all of it comes from one direction
    const float q = saturate(0.5 + 0.5 * dot(l1, n) / size);
    const float power = 1.0 + 2.0 * share;
    const float even = (1.0 - share) / (1.0 + share);
    return l0 * (even + (1.0 - even) * (power + 1.0) * pow(q, power));
}
float3 meProbeIrradiance(MEProbeSample s, float3 n)
{
    return float3(meProbeChannel(s.l0.r, float3(s.l1x.r, s.l1y.r, s.l1z.r), n), meProbeChannel(s.l0.g, float3(s.l1x.g, s.l1y.g, s.l1z.g), n),
                  meProbeChannel(s.l0.b, float3(s.l1x.b, s.l1y.b, s.l1z.b), n));
}
// What arrives from a direction (smooth: for diffuse light).
float3 meProbeRadiance(MEProbeSample s, float3 d) { return max(s.l0 + 1.5 * (s.l1x * d.x + s.l1y * d.y + s.l1z * d.z), 0.0); }
