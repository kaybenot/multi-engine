// Terrains of package me.terrain (src/Terrain.cpp).
//
// Geometry: CDLOD. Every patch is the same grid of quads (vertex input: grid coordinates) placed
// by its instance (corner, size, level); vertices read their height from the heightmap (exact
// samples, no filtering) and morph towards the next coarser grid as they near the end of their
// level's range, so neighboring levels meet without cracks or popping. The shadow passes draw
// the same patches (meIsShadowPass).
//
// Surface: the normal, curvature and holes come from a map at the heightmap's resolution (full
// detail far away even on coarse geometry). Layer weights = painted + what painting leaves x the
// layers' rules (height, slope, curvature, noise; a stack, top layer first) - the same as
// TerrainMaterial::ruleWeights in C++, keep both in sync. The four strongest layers are sampled
// (world-space UVs, a 4x larger copy mixed in far away, triplanar on cliffs for layers that want
// it), blended by their heights, then lit like every material (me_lighting.slang).
//
// Set 0 is the scene's frame set, set 1 the terrain's.
#define ME_TRANSPARENT 0
#define ME_MATERIAL_TEXTURES 4  // (me_tier.slang)
#define ME_OBJECT_LIGHT 0  // (me_baselight.slang: the ground has no light record)
#include "me_tier.slang"  // Compat: derivatives as SPIR-V 1.3
#include "me_lighting.slang"
#include "me_decals.slang"

static const uint TERRAIN_MAX_LAYERS = 16;

struct TerrainParams
{
    float4 origin;     // xyz = the terrain's corner (world), w = size (m)
    float4 grid;       // x = samples per side, y = cell size (m), z = quads per patch side, w = paint planes (0: nothing painted)
    float4 camera;     // xyz = the camera that chose the levels (world), w = debug view (TerrainDebugView)
    float4 material0;  // x = height blend 0..1, y = triplanar slope (degrees), z = distance tiling 0..1, w = distance start (m)
    float4 material1;  // x = macro variation, y = 1 / macro scale, z = layer count, w = editor highlight 0..1
    float4 morph[16];  // per level: x = where morphing starts (m), y = 1 / its length
};

struct TerrainLayerGpu
{
    float4 color;    // rgb = tint (linear), a = 1 / tiling (m)
    float4 surface;  // x = metallic, y = smoothness, z = normal strength, w = height offset
    float4 flags;    // x = albedo texture, y = normal map, z = mask map, w = triplanar
    float4 rule0;    // x = enabled x opacity, y = height min, z = height max, w = height falloff
    float4 rule1;    // x = height jitter, y = slope min, z = slope max, w = slope falloff (degrees)
    float4 rule2;    // x = curvature min, y = curvature max, z = curvature falloff, w = 1 / noise scale
    float4 rule3;    // x = noise amount, y = noise threshold, z = seed
};

struct TerrainLayers
{
    TerrainLayerGpu layer[TERRAIN_MAX_LAYERS];
};

[[vk::binding(0, 1)]] ConstantBuffer<TerrainParams> terrain;
[[vk::binding(1, 1)]] Texture2D<float> heightMap;      // meters above the corner, one texel per sample
[[vk::binding(2, 1)]] Sampler2D derivedMap;            // normal xz, curvature, hole (linear, clamp)
[[vk::binding(3, 1)]] Sampler2DArray paintMap;         // painted weights: up to 4 planes of 4 layers (linear, clamp)
[[vk::binding(4, 1)]] Sampler2DArray albedoArray;      // per layer: rgb albedo (sRGB), a = height (repeat, mips)
[[vk::binding(5, 1)]] Sampler2DArray normalArray;      // per layer: rg = normal xy, b = occlusion, a = smoothness
[[vk::binding(6, 1)]] ConstantBuffer<TerrainLayers> layers;

// ------------------------------------------------------------------------------ noise (TerrainMaterial.cpp)
uint terrainHash(int x, int z, uint seed)
{
    uint h = uint(x) * 374761393u + uint(z) * 668265263u + seed * 1442695041u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}

float terrainValueNoise(float2 p, uint seed)
{
    float2 f = floor(p);
    int2 i = int2(f);
    float2 t = p - f;
    t = t * t * (3.0 - 2.0 * t);
    const float inv = 1.0 / 4294967295.0;
    float a = float(terrainHash(i.x, i.y, seed)) * inv;
    float b = float(terrainHash(i.x + 1, i.y, seed)) * inv;
    float c = float(terrainHash(i.x, i.y + 1, seed)) * inv;
    float d = float(terrainHash(i.x + 1, i.y + 1, seed)) * inv;
    float top = a + (b - a) * t.x;
    float bottom = c + (d - c) * t.x;
    return top + (bottom - top) * t.y;
}

float terrainNoise(float2 p, uint seed)
{
    float sum = 0.0, amp = 0.5, norm = 0.0;
    for (uint o = 0; o < 3; ++o)
    {
        sum += terrainValueNoise(p, seed + o * 1013u) * amp;
        norm += amp;
        p = float2(p.x * 1.6 - p.y * 1.2 + 17.31, p.x * 1.2 + p.y * 1.6 - 9.17);
        amp *= 0.5;
    }
    return sum / norm;
}

float terrainBand(float x, float lo, float hi, float falloff, float domainMin, float domainMax)
{
    float f = max(falloff, 1e-4);
    float lower = lo <= domainMin ? 1.0 : smoothstep(lo - f, lo + f, x);
    float upper = hi >= domainMax ? 1.0 : 1.0 - smoothstep(hi - f, hi + f, x);
    return lower * upper;
}

float terrainRuleMask(uint index, float height, float slope, float curvature, float2 xz)
{
    TerrainLayerGpu l = layers.layer[index];
    if (l.rule0.x <= 0.0)
        return 0.0;
    uint seed = uint(l.rule3.z + 0.5);
    float invScale = l.rule2.w;
    float h = height;
    if (l.rule1.x > 0.0)
        h += (terrainNoise(float2(xz.x * invScale * 0.7 + 3.1, xz.y * invScale * 0.7 - 7.7), seed + 77u) - 0.5) * 2.0 * l.rule1.x;
    float m = l.rule0.x;
    m *= terrainBand(h, l.rule0.y, l.rule0.z, l.rule0.w, -10000.0, 10000.0);
    m *= terrainBand(slope, l.rule1.y, l.rule1.z, l.rule1.w, 0.0, 90.0);
    m *= terrainBand(curvature, l.rule2.x, l.rule2.y, l.rule2.z, -1.0, 1.0);
    if (l.rule3.x > 0.0 && m > 0.0)
    {
        float n = terrainNoise(xz * invScale, seed);
        float patch = smoothstep(l.rule3.y - 0.08, l.rule3.y + 0.08, n);
        m *= 1.0 + (patch - 1.0) * saturate(l.rule3.x);
    }
    return saturate(m);
}

// ------------------------------------------------------------------------------ vertices
struct TerrainVaryings
{
    float4 position : SV_Position;
    float3 positionWS;
    float2 local;      // meters from the corner
    float2 grid;       // grid coordinates of the patch (wireframe view)
    nointerpolation float level;
};

float terrainHeight(float2 local)
{
    float n = terrain.grid.x;
    int2 s = clamp(int2(round(local / terrain.grid.y)), int2(0, 0), int2(int(n) - 1, int(n) - 1));
    return heightMap.Load(int3(s, 0));
}

[shader("vertex")]
TerrainVaryings vsTerrain([[vk::location(0)]] float2 grid, [[vk::location(1)]] float4 patch)
{
    // patch: xy = corner (m from the terrain's corner), z = size (m), w = level
    float quads = terrain.grid.z;
    float2 local = patch.xy + grid / quads * patch.z;
    float fineHeight = terrainHeight(local);
    float3 world = terrain.origin.xyz + float3(local.x, fineHeight, local.y);
    uint level = uint(patch.w + 0.5);
    float4 morph = terrain.morph[min(level, 15u)];
    float k = saturate((distance(world, terrain.camera.xyz) - morph.x) * morph.y);
    // odd grid lines slide onto the even ones below them: the next level's grid
    float2 odd = frac(grid * 0.5) * 2.0;
    float2 coarse = patch.xy + (grid - odd) / quads * patch.z;
    float2 morphed = patch.xy + (grid - odd * k) / quads * patch.z;
    float height = lerp(fineHeight, terrainHeight(coarse), k);

    TerrainVaryings o;
    o.local = morphed;
    o.positionWS = terrain.origin.xyz + float3(morphed.x, height, morphed.y);
    // The edge of a terrain reaches a hair (half a pixel) over the next one: their heights are rounded in their own
    // files, and what is behind would shine through the seam.
    float size = terrain.origin.w;
    float2 outward = select(morphed <= 0.0, float2(-1.0, -1.0), select(morphed >= size * 0.99999, float2(1.0, 1.0), float2(0.0, 0.0)));
    o.positionWS.xz += outward * (0.005 + 0.0005 * distance(world, terrain.camera.xyz));
    o.position = meWorldToClip(meIsShadowPass() ? meShadowCasterPosition(o.positionWS) : o.positionWS);
    o.grid = grid;
    o.level = patch.w + k + terrain.morph[0].z;
    return o;
}

// ------------------------------------------------------------------------------ surface
struct TerrainGeometry
{
    float3 normal;
    float curvature;
    float hole;
    float height;  // meters above the corner
    float slope;   // degrees
};

TerrainGeometry terrainGeometry(TerrainVaryings v)
{
    float n = terrain.grid.x;
    float2 uv = (v.local / terrain.grid.y + 0.5) / n;
    float4 d = derivedMap.Sample(uv);
    TerrainGeometry g;
    float2 xz = d.xy * 2.0 - 1.0;
    g.normal = normalize(float3(xz.x, sqrt(saturate(1.0 - dot(xz, xz))), xz.y));
    g.curvature = d.z * 2.0 - 1.0;
    g.hole = d.w;
    g.height = v.positionWS.y - terrain.origin.y;
    g.slope = degrees(acos(saturate(g.normal.y)));
    return g;
}

void terrainWeights(TerrainGeometry g, float2 local, float2 worldXZ, out float w[TERRAIN_MAX_LAYERS])
{
    uint count = uint(terrain.material1.z + 0.5);
    for (uint i = 0; i < TERRAIN_MAX_LAYERS; ++i)
        w[i] = 0.0;
    // rules: a stack, the top layer first
    float remaining = 1.0;
    for (int i = int(count) - 1; i >= 1; --i)
    {
        float m = remaining * terrainRuleMask(uint(i), g.height, g.slope, g.curvature, worldXZ);
        w[i] = m;
        remaining -= m;
    }
    w[0] = max(remaining, 0.0);
    // painting
    float painted[TERRAIN_MAX_LAYERS];
    float sum = 0.0;
    float2 puv = local / terrain.origin.w;
    uint planes = min((count + 3u) / 4u, uint(terrain.grid.w + 0.5));
    for (uint p = 0; p < 4u; ++p)
    {
        float4 v = p < planes ? paintMap.Sample(float3(puv, float(p))) : float4(0, 0, 0, 0);
        painted[p * 4 + 0] = v.x;
        painted[p * 4 + 1] = v.y;
        painted[p * 4 + 2] = v.z;
        painted[p * 4 + 3] = v.w;
    }
    for (uint i = 0; i < count; ++i)
        sum += painted[i];
    float free = saturate(1.0 - sum);
    float scale = sum > 1.0 ? 1.0 / sum : 1.0;
    for (uint i = 0; i < count; ++i)
        w[i] = painted[i] * scale + free * w[i];
}

struct TerrainLayerSample
{
    float3 albedo;
    float height;
    float3 normal;  // world
    float occlusion;
    float smoothness;
    float metallic;
};

// The UDN blend of a tangent-space normal for the three projections (Ben Golus, "Normal Mapping for a Triplanar Shader").
// Green leans towards the top of the image, and V, which follows the world's axes here, grows down it: y turns around.
float3 terrainUnpackNormal(float4 t, float strength)
{
    float2 xy = (t.xy * 2.0 - 1.0) * float2(strength, -strength);
    return float3(xy, sqrt(saturate(1.0 - dot(xy, xy))));
}

struct TerrainProjection
{
    float2 uv;
    float2 dx, dy;
};

TerrainLayerSample terrainSampleLayer(uint index, float3 positionWS, float3 n, float3 blend, bool triplanar, float farMix,
                                      TerrainProjection px, TerrainProjection py, TerrainProjection pz)
{
    TerrainLayerGpu l = layers.layer[index];
    float scale = l.color.a;
    float layer = float(index);
    TerrainLayerSample s;
    float4 albedo = 0, nrm = 0;
    float3 worldNormal = 0;
    // up to three projections (y only when not triplanar); each with the far copy mixed in
    float3 weights = triplanar ? blend : float3(0, 1, 0);
    [unroll]
    for (uint axis = 0; axis < 3; ++axis)
    {
        float wgt = axis == 0 ? weights.x : axis == 1 ? weights.y : weights.z;
        if (wgt <= 0.001)
            continue;
        TerrainProjection p = axis == 0 ? px : axis == 1 ? py : pz;
        float2 uv = p.uv * scale, dx = p.dx * scale, dy = p.dy * scale;
        float4 a = albedoArray.SampleGrad(float3(uv, layer), dx, dy);
        float4 b = normalArray.SampleGrad(float3(uv, layer), dx, dy);
        if (farMix > 0.001)
        {
            a = lerp(a, albedoArray.SampleGrad(float3(uv * 0.25, layer), dx * 0.25, dy * 0.25), farMix);
            b = lerp(b, normalArray.SampleGrad(float3(uv * 0.25, layer), dx * 0.25, dy * 0.25), farMix);
        }
        albedo += a * wgt;
        nrm += b * wgt;
        float3 t = terrainUnpackNormal(b, l.surface.z);
        float3 w;
        if (axis == 0)
            w = float3(t.xy + n.zy, abs(t.z) * n.x).zyx;
        else if (axis == 1)
            w = float3(t.xy + n.xz, abs(t.z) * n.y).xzy;
        else
            w = float3(t.xy + n.xy, abs(t.z) * n.z);
        worldNormal += w * wgt;
    }
    s.albedo = albedo.rgb * l.color.rgb;
    s.height = saturate(albedo.a + l.surface.w);
    // layers without a texture: a little grain so flat colors do not look like plastic
    if (l.flags.x < 0.5)
    {
        float2 world = meAbsoluteWorld(positionWS).xz;  // (not the render space: it moves)
        float grain = terrainNoise(world * scale * 6.0, index * 31u + 7u);
        float fine = terrainValueNoise(world * scale * 23.0, index * 31u + 11u);
        s.albedo *= 0.88 + 0.18 * grain + 0.06 * (fine - 0.5);
        s.height = saturate(grain * 0.8 + 0.1 + l.surface.w);
    }
    s.normal = l.flags.y > 0.5 ? normalize(worldNormal) : n;
    s.occlusion = l.flags.z > 0.5 ? nrm.b : 1.0;
    s.smoothness = l.surface.y * (l.flags.z > 0.5 ? nrm.a : 1.0);
    s.metallic = l.surface.x;
    return s;
}

struct TerrainPixel
{
    MESurface surface;
    float weights[TERRAIN_MAX_LAYERS];
};

TerrainPixel terrainPixel(TerrainVaryings v, TerrainGeometry g)
{
    TerrainPixel px;
    terrainWeights(g, v.local, meAbsoluteWorld(v.positionWS).xz, px.weights);
    uint count = uint(terrain.material1.z + 0.5);
    // the four strongest layers
    uint top[4] = {0, 0, 0, 0};
    float topW[4] = {-1, -1, -1, -1};
    for (uint i = 0; i < count; ++i)
    {
        float w = px.weights[i];
        if (w <= topW[3])
            continue;
        uint slot = 3;
        while (slot > 0 && w > topW[slot - 1])
        {
            top[slot] = top[slot - 1];
            topW[slot] = topW[slot - 1];
            --slot;
        }
        top[slot] = i;
        topW[slot] = w;
    }
    // projections (derivatives taken here, outside any branch)
    float3 p = v.positionWS;
    TerrainProjection px_, py_, pz_;
    px_.uv = p.zy;
    px_.dx = ddx(p.zy);
    px_.dy = ddy(p.zy);
    py_.uv = p.xz;
    py_.dx = ddx(p.xz);
    py_.dy = ddy(p.xz);
    pz_.uv = p.xy;
    pz_.dx = ddx(p.xy);
    pz_.dy = ddy(p.xy);
    float3 blend = pow(abs(g.normal), float3(4, 4, 4));
    blend /= max(blend.x + blend.y + blend.z, 1e-5);
    float cliff = smoothstep(terrain.material0.y - 6.0, terrain.material0.y + 2.0, g.slope);
    float dist = distance(p, meFrame.cameraPos.xyz);
    float farMix = saturate((dist - terrain.material0.w) / max(terrain.material0.w, 1.0)) * terrain.material0.z;

    TerrainLayerSample s[4];
    float h[4];
    float total = 0.0;
    for (uint k = 0; k < 4; ++k)
    {
        if (topW[k] <= 0.0)
        {
            h[k] = 0.0;
            topW[k] = 0.0;
            continue;
        }
        bool tri = layers.layer[top[k]].flags.w > 0.5 && cliff > 0.001;
        s[k] = terrainSampleLayer(top[k], p, g.normal, lerp(float3(0, 1, 0), blend, cliff), tri, farMix, px_, py_, pz_);
        h[k] = s[k].height;
        total += topW[k];
    }
    // height blending: the layer whose texture is higher wins near transitions
    float depth = lerp(1.0, 0.05, saturate(terrain.material0.x));
    float peak = -1e9;
    for (uint k = 0; k < 4; ++k)
        if (topW[k] > 0.0)
            peak = max(peak, h[k] + topW[k] / max(total, 1e-5));
    float bw[4];
    float bsum = 0.0;
    for (uint k = 0; k < 4; ++k)
    {
        float lin = topW[k] / max(total, 1e-5);
        float hb = topW[k] > 0.0 ? max(h[k] + lin - (peak - depth), 0.0) : 0.0;
        bw[k] = hb;
        bsum += hb;
    }
    MESurface surface;
    surface.baseColor = 0;
    surface.normalWS = 0;
    surface.metallic = 0;
    surface.smoothness = 0;
    surface.occlusion = 0;
    surface.emission = 0;
    surface.alpha = 1;
    surface.light = meNoBaseLight();
    for (uint k = 0; k < 4; ++k)
    {
        if (topW[k] <= 0.0)
            continue;
        float lin = topW[k] / max(total, 1e-5);
        float w = lerp(lin, bw[k] / max(bsum, 1e-5), saturate(terrain.material0.x * 2.0));
        surface.baseColor += s[k].albedo * w;
        surface.normalWS += s[k].normal * w;
        surface.metallic += s[k].metallic * w;
        surface.smoothness += s[k].smoothness * w;
        surface.occlusion += s[k].occlusion * w;
    }
    surface.normalWS = normalize(surface.normalWS + g.normal * 1e-4);
    // large-scale variation: brightness and warmth drift over the land
    if (terrain.material1.x > 0.0)
    {
        float2 m = meAbsoluteWorld(v.positionWS).xz * terrain.material1.y;
        float bright = terrainNoise(m, 911u);
        float warm = terrainNoise(m * 0.7 + 31.0, 4517u);
        float3 tint = float3(1.0 + (warm - 0.5) * 0.25, 1.0, 1.0 - (warm - 0.5) * 0.3) * (0.78 + bright * 0.44);
        surface.baseColor *= lerp(float3(1, 1, 1), tint, saturate(terrain.material1.x));
    }
    // gullies hold shadow, ridges catch light (a hint of the detail the heightmap knows)
    surface.occlusion *= saturate(1.0 - max(g.curvature, 0.0) * 0.35);
    px.surface = surface;
    return px;
}

float3 terrainDebugColor(TerrainVaryings v, TerrainGeometry g, float weights[TERRAIN_MAX_LAYERS], uint mode)
{
    if (mode == 1)  // slope: green walkable, orange steep, red too steep for characters
        return g.slope < 35.0 ? float3(0.15, 0.6, 0.2) : g.slope < 50.0 ? float3(0.9, 0.55, 0.1) : float3(0.85, 0.12, 0.1);
    if (mode == 2)  // level of detail
    {
        static const float3 colors[8] = {float3(0.9, 0.2, 0.2), float3(0.9, 0.6, 0.1), float3(0.9, 0.9, 0.2), float3(0.3, 0.85, 0.3),
                                         float3(0.2, 0.75, 0.9), float3(0.3, 0.4, 0.95), float3(0.7, 0.35, 0.9), float3(0.9, 0.9, 0.9)};
        uint l = min(uint(v.level), 7u);
        return lerp(colors[l], colors[min(l + 1, 7u)], frac(v.level));
    }
    if (mode == 3)  // layers: their tints by weight
    {
        float3 c = 0;
        uint count = uint(terrain.material1.z + 0.5);
        for (uint i = 0; i < count; ++i)
            c += layers.layer[i].color.rgb * weights[i];
        return c;
    }
    return float3(0.5, 0.5, 0.5);
}

[shader("fragment")]
float4 psTerrain(TerrainVaryings v) : SV_Target
{
    TerrainGeometry g = terrainGeometry(v);
    if (g.hole > 0.5)
        discard;
    TerrainPixel px = terrainPixel(v, g);
    uint mode = uint(terrain.camera.w + 0.5);
    if (mode >= 1 && mode <= 3)
    {
        px.surface.baseColor = terrainDebugColor(v, g, px.weights, mode);
        px.surface.metallic = 0.0;
        px.surface.smoothness = 0.2;
    }
    meApplyDecals(px.surface, v.positionWS, g.normal, 1u);  // (the ground is on layer 0, like a new Model)
    float3 color = meShadeLit(px.surface, v.positionWS, meViewDirection(v.positionWS));
    if (mode == 4)  // wireframe: the patches' quads over the lit terrain
    {
        float2 f = abs(frac(v.grid - 0.5) - 0.5) / max(fwidth(v.grid), 1e-5);
        float edge = 1.0 - saturate(min(f.x, f.y));
        color = lerp(color, float3(0.0, 0.0, 0.0), edge * 0.8);
    }
    color = lerp(color, float3(1.0, 0.65, 0.05), terrain.material1.w * 0.25);
    return float4(color, meOpaqueAlpha(px.surface.smoothness));
}

// Depth + normals prepass (prepass.slang's output: the world normal).
[shader("fragment")]
float4 psTerrainPrepass(TerrainVaryings v) : SV_Target
{
    TerrainGeometry g = terrainGeometry(v);
    if (g.hole > 0.5)
        discard;
    return float4(g.normal * 0.5 + 0.5, 1.0);
}

// Shadow maps: only the holes need a fragment stage.
[shader("fragment")]
void psTerrainShadow(TerrainVaryings v)
{
    TerrainGeometry g = terrainGeometry(v);
    if (g.hole > 0.5)
        discard;
}
