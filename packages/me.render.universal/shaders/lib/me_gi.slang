// Multi Engine shader library: global illumination from probes (src/GlobalIllumination.cpp,
// docs/design/shadows-gi.md §4). Cascades of probe grids around the camera (clipmaps, addressed
// toroidally) hold the light arriving from every direction (irradiance, octahedral 6 x 6 texels per
// probe) and how far the scene is in every direction (mean distance and its square, 8 x 8), both
// updated a few hundred probes per frame by rays traced through a distance field of the scene.
// meIndirectDiffuse() blends the 8 probes around a point (trilinear, weighted by the normal and
// by visibility - Chebyshev - so light does not leak through walls); meShadeLit uses it instead of
// the sky's ambient light when the map turns global illumination on.
#pragma once
#include "me_core.slang"

static const uint ME_GI_GRID_X = 16, ME_GI_GRID_Y = 12, ME_GI_GRID_Z = 16;
static const uint ME_GI_IRRADIANCE_TILE = 8;   // 6 x 6 + a border of 1
static const uint ME_GI_VISIBILITY_TILE = 10;  // 8 x 8 + a border of 1

[[vk::binding(21, 0)]] Texture2DArray<float4> meGiIrradiance;  // layer = cascade
[[vk::binding(22, 0)]] Texture2DArray<float4> meGiVisibility;  // rg = mean distance, mean squared distance (m)
[[vk::binding(23, 0)]] StructuredBuffer<float4> meGiProbes;     // per probe: xyz = offset from its grid point (m), w = 0 off / 1 on

bool meGiEnabled() { return meFrame.gi0.x > 0.5; }

// ------------------------------------------------------------------------------ octahedral mapping
float2 meOctEncode(float3 n)
{
    n /= (abs(n.x) + abs(n.y) + abs(n.z));
    float2 e = n.y >= 0.0 ? n.xz : (1.0 - abs(n.zx)) * select(n.xz >= 0.0, float2(1, 1), float2(-1, -1));
    return e * 0.5 + 0.5;  // 0..1
}
float3 meOctDecode(float2 uv)
{
    float2 e = uv * 2.0 - 1.0;
    float3 n = float3(e.x, 1.0 - abs(e.x) - abs(e.y), e.y);
    if (n.y < 0.0)
        n.xz = (1.0 - abs(n.zx)) * select(n.xz >= 0.0, float2(1, 1), float2(-1, -1));
    return normalize(n);
}

// ------------------------------------------------------------------------------ probe addressing
// Cascade c: meFrame.giCascade[c].xyz = the grid's first cell (integer world cell coordinates),
// w = probe spacing (m). A probe's grid point is cell x spacing (world space, absolute).
uint3 meGiPhysical(int3 cell)
{
    int3 dims = int3(ME_GI_GRID_X, ME_GI_GRID_Y, ME_GI_GRID_Z);
    return uint3(((cell % dims) + dims) % dims);
}
uint meGiProbeIndex(uint cascade, uint3 physical)
{
    return cascade * (ME_GI_GRID_X * ME_GI_GRID_Y * ME_GI_GRID_Z) + (physical.z * ME_GI_GRID_Y + physical.y) * ME_GI_GRID_X + physical.x;
}
// The texel (pixel coordinates in the cascade's atlas layer) of a direction in a probe's tile.
float2 meGiTileUv(uint3 physical, float3 dir, uint tile, float2 atlasSize)
{
    float2 corner = float2((physical.x + physical.y * ME_GI_GRID_X) * tile, physical.z * tile);
    float2 inside = 1.0 + meOctEncode(dir) * float(tile - 2);
    return (corner + inside) / atlasSize;
}

// Irradiance / pi arriving at a surface (what albedo is multiplied by, like meAmbient), from the
// probes of one cascade; weight = how much of the cascade covered the point (0 outside).
float3 meGiSampleCascade(uint c, float3 worldPos, float3 n, float3 v, out float weight)
{
    weight = 0;
    float4 cascade = meFrame.giCascade[c];
    float spacing = cascade.w;
    // a little off the surface along its normal: fewer self-shadowing probes. (No offset towards the
    // viewer: it made the bounce light slide over surfaces while the camera moved.)
    float3 p = worldPos + n * (0.25 * spacing);
    float3 local = p / spacing - cascade.xyz;  // grid units from the first cell
    float3 dims = float3(ME_GI_GRID_X, ME_GI_GRID_Y, ME_GI_GRID_Z);
    if (any(local < 0.0) || any(local > dims - 1.0))
        return 0;
    int3 base = int3(floor(local));
    float3 t = local - float3(base);
    float3 sum = 0;
    float total = 0;
    float settled = 0;  // how much of the trilinear weight sits on probes that are on and settled
    float2 irrSize = float2(ME_GI_GRID_X * ME_GI_GRID_Y * ME_GI_IRRADIANCE_TILE, ME_GI_GRID_Z * ME_GI_IRRADIANCE_TILE);
    float2 visSize = float2(ME_GI_GRID_X * ME_GI_GRID_Y * ME_GI_VISIBILITY_TILE, ME_GI_GRID_Z * ME_GI_VISIBILITY_TILE);
    for (uint i = 0; i < 8; ++i)
    {
        int3 o = int3(i & 1, (i >> 1) & 1, (i >> 2) & 1);
        int3 cell = int3(cascade.xyz) + base + o;
        uint3 phys = meGiPhysical(cell);
        float4 probe = meGiProbes[meGiProbeIndex(c, phys)];
        float3 tri = select(o != 0, t, 1.0 - t);
        float trilinear = tri.x * tri.y * tri.z;
        if (trilinear < 0.002)
            continue;  // a corner the point hardly touches: skip its two texture reads
        if (probe.w < 0.5)
            continue;  // inside geometry
        float4 irr4 = meGiIrradiance.SampleLevel(meSkySampler, float3(meGiTileUv(phys, n, ME_GI_IRRADIANCE_TILE, irrSize), float(c)), 0);
        // a probe that just entered the grid fades in over its first updates (alpha: 0.25 per update)
        float age = saturate(irr4.a);
        if (age < 0.01)
            continue;
        settled += trilinear * age;
        float3 probePos = float3(cell) * spacing + probe.xyz;
        float3 toProbe = probePos - p;
        float dist = max(length(toProbe), 1e-4);
        float3 dir = toProbe / dist;
        float w = trilinear * age;
        // probes behind the surface count less (smooth: no seams where the normal turns)
        float facing = (dot(dir, n) + 1.0) * 0.5;
        w *= facing * facing + 0.2;
        // visibility: is the point farther from the probe than what the probe sees in its direction?
        float2 m = meGiVisibility.SampleLevel(meSkySampler, float3(meGiTileUv(phys, -dir, ME_GI_VISIBILITY_TILE, visSize), float(c)), 0).rg;
        if (dist > m.x)
        {
            float variance = abs(m.y - m.x * m.x);
            float d = dist - m.x;
            float chebyshev = variance / (variance + d * d);
            w *= max(chebyshev * chebyshev * chebyshev, 0.0);
        }
        w = max(w, 1e-6 * age);
        sum += sqrt(max(irr4.rgb, 0.0)) * w;  // blended in a perceptual space (fewer dark rings)
        total += w;
    }
    if (total <= 0)
        return 0;
    // the cascade counts as much as it has settled probes here (new probes at the grid's moving edge never
    // pop in), faded out over the outermost cell of the range the grid always covers around the camera
    // (-7..+7 cells, vertically -5..+5: GlobalIllumination places it so), measured from the camera itself:
    // measured from the grid, a point near its edge gained or lost a whole cell of fade whenever the grid moved
    float3 half = float3((ME_GI_GRID_X - 1) / 2, (ME_GI_GRID_Y - 1) / 2, (ME_GI_GRID_Z - 1) / 2);
    float3 rel = abs(p - (meFrame.cameraPos.xyz + meFrame.origin.xyz)) / spacing;
    float3 edge = half - 1.0 - rel;  // (one cell in: probes that just entered the grid stay out of the fade)
    weight = saturate(min(edge.x, min(edge.y, edge.z))) * saturate(settled * 1.25);
    float3 r = sum / total;
    return r * r;
}

// Diffuse light arriving at a surface point (what albedo is multiplied by), in the image's units
// (pre-exposed). positionWS: render space. Falls back to meAmbient(n) where no cascade reaches.
float3 meIndirectDiffuseGI(float3 positionWS, float3 n, float3 v, float3 fallback)
{
    float3 worldPos = meAbsoluteWorld(positionWS);
    uint count = uint(meFrame.gi0.z);
    float3 result = 0;
    float remaining = 1.0;
    for (uint c = 0; c < count && remaining > 0.001; ++c)
    {
        float w;
        float3 irr = meGiSampleCascade(c, worldPos, n, v, w);
        result += irr * (w * remaining);
        remaining *= 1.0 - w;
    }
    // the probes hold light without the pre-exposure (it changes with the automatic exposure): gi0.y = intensity x pre-exposure
    return result * meFrame.gi0.y + fallback * remaining;
}
